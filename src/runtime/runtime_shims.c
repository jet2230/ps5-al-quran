// ps5-homebrew-ui - Process-level runtime shims for the OpenGL runtime.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Adapted from ps5-opengl native-app/runtime_shims.c: the app log receipt,
// the never-return main policy, and libc entry points the clean-room libc
// shim does not provide but the statically linked Mesa runtime references.

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern int sceKernelUsleep(uint32_t microseconds);
extern uint64_t sceKernelGetProcessTime(void);

/* The log goes into the title's own storage (a sandbox has no /data). While
 * the title runs, FTP reads it at
 * /mnt/sandbox/<TITLE_ID>_000/download0/alquran/dev/app.log. */
#define HUI_PARENT_DIR "/download0/alquran"
#define HUI_DATA_DIR HUI_PARENT_DIR "/dev"
#define HUI_LOG_MAX 320

/* Prefer the install volume for the log receipt: /app0 is the title's own
 * folder on real disk (/data/homebrew/...), which survives the sandbox
 * teardown that deletes the download area, so the log can still be pulled
 * after the app exits. Fall back to the sandbox when /app0 is not writable. */
static const char *hui_log_dir(void)
{
    static char dir[HUI_LOG_MAX];
    mkdir("/app0", 0755);
    mkdir("/app0/dev", 0755);
    FILE *probe = fopen("/app0/dev/.probe", "w");
    if (probe != NULL)
    {
        fclose(probe);
        remove("/app0/dev/.probe");
        snprintf(dir, sizeof(dir), "/app0/dev");
        return dir;
    }
    mkdir(HUI_PARENT_DIR, 0755);
    mkdir(HUI_DATA_DIR, 0755);
    snprintf(dir, sizeof(dir), "%s", HUI_DATA_DIR);
    return dir;
}

__attribute__((constructor)) static void hui_open_log(void)
{
    const char *log_dir = hui_log_dir();
    char log_path[HUI_LOG_MAX];
    char prev_path[HUI_LOG_MAX];
    snprintf(log_path, sizeof(log_path), "%s/app.log", log_dir);
    snprintf(prev_path, sizeof(prev_path), "%s/app.prev.log", log_dir);
    /* Keep the previous launch's log for post-close inspection. */
    rename(log_path, prev_path);
    FILE *stream = freopen(log_path, "w", stdout);
    /* Start a fresh receipt, then make both streams append-only. They are
     * fully buffered (32 KiB), not unbuffered: every log line used to be a
     * write() syscall, and the GL driver's periodic diagnostic dump (~13
     * lines) lands inside the render loop — on a volume whose small writes
     * cost tens of milliseconds each, the dump alone froze frames for
     * 0.9-18 s (observed 2026-12-13, attributed to present). Buffering
     * batches the spam into one syscall per 32 KiB. The cost is up to 32
     * KiB of log lost on a hard kill; catchReturnFromMain() still flushes,
     * and the frame-loop stall report force-flushes itself (main.cpp). */
    if (stream != NULL)
        stream = freopen(log_path, "a", stdout);
    if (stream != NULL)
        setvbuf(stream, NULL, _IOFBF, 32768);
    stream = freopen(log_path, "a", stderr);
    if (stream != NULL)
        setvbuf(stream, NULL, _IOFBF, 32768);
}

/* Returning from main or calling exit() crashes a native title; stay alive
 * until the shell closes the title. */
__attribute__((noreturn)) void catchReturnFromMain(int status)
{
    printf("[HUI] main returned status=%d\n", status);
    fflush(NULL);
    for (;;)
        sceKernelUsleep(100000);
}

void hui_glapi_tls_context_init(void) __asm__("_ZTH23_mesa_glapi_tls_Context");

void hui_glapi_tls_context_init(void)
{
}

__attribute__((noreturn)) void __assert(const char *function, const char *file, int line,
                                        const char *expression)
{
    fprintf(stderr, "[HUI] assertion failed: %s (%s:%d, %s)\n", expression, file, line, function);
    abort();
}

/* The OpenGL runtime's shader cache (PS5_SHADER_CACHE_DIR) writes through
 * mkstemp(). The SDK binds mkstemp and isatty to libScePosixForWebKit, a
 * system library a native title does not load: a call jumps to address 0, and
 * an app that sets the cache folder stops at its first shader. These
 * definitions are linked instead of those imports. */
int mkstemps(char *template_name, int suffix_length)
{
    static const char letters[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    static unsigned counter;
    const size_t length = template_name ? strlen(template_name) : 0;

    if (suffix_length < 0 || length < (size_t)suffix_length + 6u)
    {
        errno = EINVAL;
        return -1;
    }
    char *name = template_name + length - (size_t)suffix_length - 6u;
    for (int i = 0; i < 6; ++i)
    {
        if (name[i] != 'X')
        {
            errno = EINVAL;
            return -1;
        }
    }
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        uint64_t value = sceKernelGetProcessTime() +
                         (uint64_t)__atomic_add_fetch(&counter, 1u, __ATOMIC_RELAXED) *
                             UINT64_C(0x9E3779B97F4A7C15);
        for (int i = 0; i < 6; ++i)
        {
            name[i] = letters[value % 36u];
            value /= 36u;
        }
        const int file = open(template_name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (file >= 0 || errno != EEXIST)
            return file;
    }
    errno = EEXIST;
    return -1;
}

int mkstemp(char *template_name)
{
    return mkstemps(template_name, 0);
}

int isatty(int descriptor)
{
    (void)descriptor;
    errno = ENOTTY;
    return 0;
}

/* The console's splash picture stays up until the app has presented its first
 * frame. The OpenGL runtime asks to hide it as soon as the display opens,
 * which leaves a black screen while programs build and fonts load (several
 * seconds at 4K). The build routes every such call here (--wrap), and
 * sys::hide_splash_screen() lets them through. */
extern int __real_sceSystemServiceHideSplashScreen(void);
static int hui_splash_released;

void hui_release_splash(void)
{
    hui_splash_released = 1;
}

int __wrap_sceSystemServiceHideSplashScreen(void)
{
    return hui_splash_released ? __real_sceSystemServiceHideSplashScreen() : 0;
}

/* The build wraps the sysmodule loader family (--wrap=sceSysmoduleLoadModule,
 * build.sh) so module loads are intercepted app-side. libSceVideodec2 (the
 * game-process sysmodule, id 207) is NOT auto-loaded from the eboot's module
 * metadata: until it is loaded the ten sceVideodec2 imports stay null and the
 * first decoder call jumps to address 0 (the RIP=0 crash on the Showcase
 * screen). Forward to the real loader — the idempotent call in vdec_native.cpp
 * brings the module up before any decode, exactly as EVO's probe does. */
extern int __real_sceSysmoduleLoadModule(uint16_t id);
int __wrap_sceSysmoduleLoadModule(uint16_t id)
{
    return __real_sceSysmoduleLoadModule(id);
}

void openlog(const char *identifier, int option, int facility)
{
    (void)identifier;
    (void)option;
    (void)facility;
}

FILE *popen(const char *command, const char *mode)
{
    (void)command;
    (void)mode;
    errno = ENOSYS;
    return NULL;
}

int pclose(FILE *stream)
{
    (void)stream;
    errno = ENOSYS;
    return -1;
}
