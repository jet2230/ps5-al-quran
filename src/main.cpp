// Al-Quran - Application entry point: the display, the fonts, the
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// controller, the audio and the frame loop that drives the screens.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/app.hpp"
#include "audio/cues.hpp"
#include "audio/mixer.hpp"
#include "core/diag.hpp"
#include "core/input.hpp"
#include "core/save_file.hpp"
#include "gfx/renderer.hpp"
#include "platform/ps5/audio_out.hpp"
#include "platform/ps5/display_egl.hpp"
#include "platform/ps5/pad.hpp"
#include "platform/ps5/system.hpp"
#include "ui/fonts.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace
{

// The install folder is /app0 inside the app: the persistent, writable
// volume that survives reboots. The reader's store lives there too - the
// sandbox download area (/download0) only exists while the title runs and
// is torn down afterwards, so a user.db kept there cannot be reopened
// after a reboot, and nothing recreates its folder (SQLite will not make
// a missing parent directory).
constexpr const char *kAssets = "/app0/assets";
constexpr const char *kDataRoot = "/app0/alquran";

bool load_font(hui::gfx::Renderer &renderer, const char *name, hui::gfx::Font *font,
               hui::ui::FontRef *ref)
{
    std::string data;
    const std::string path = std::string(kAssets) + "/fonts/" + name;
    if (!hui::save::read_file(path, &data) || !font->load(data))
    {
        hui::sys::log("[alquran] font %s failed: %s", name, font->error().c_str());
        return false;
    }
    ref->font = font;
    ref->texture = renderer.batch().create_font_texture(*font);
    return true;
}

} // namespace

int main()
{
    // 4K when the display carries it, 1080p otherwise. The interface is laid
    // out in a virtual 1920 x 1080 canvas either way and scaled to the
    // surface, so one layout serves both.
    hui::ps5::Display display;
    if (!display.open(3840, 2160) && !display.open(1920, 1080))
    {
        hui::sys::log("[alquran] fatal: display open failed");
        hui::sys::park();
    }
    hui::sys::log("[alquran] display %dx%d", display.width(), display.height());
    // Build fingerprint (skill rule: name the build that ran before
    // re-debugging a report): home-fish backdrop + draw-side split, 2026-12-19.
    hui::sys::log("[alquran] build fingerprint: homebg-vidupl 2026-12-19");

    hui::gfx::Renderer renderer;
    hui::gfx::Font regular;
    hui::gfx::Font semibold;
    hui::gfx::Font display_font;
    hui::gfx::Font mono;
    hui::ui::Fonts fonts;
    if (!renderer.init() ||
        !load_font(renderer, "inter-regular.huifont", &regular, &fonts.regular) ||
        !load_font(renderer, "inter-semibold.huifont", &semibold, &fonts.semibold) ||
        !load_font(renderer, "montserrat-medium.huifont", &display_font, &fonts.display) ||
        !load_font(renderer, "dejavu-sans-mono.huifont", &mono, &fonts.mono))
    {
        hui::sys::log("[alquran] fatal: renderer or font init failed");
        hui::sys::park();
    }

    // The basic Inter bakes carry ASCII and a few symbols only, so registry
    // names like "Diyanet İşleri" or "Süleyman Ateş" drew as "?". One
    // fallback atlas behind every UI face (the kit's Noto bake) supplies the
    // accents, Greek, Cyrillic, Hebrew and symbols the main faces lack;
    // Font::resolve tries the main face, then the fallback, and only then
    // "?". Arabic and the bundled scripts still come from the ComplexText
    // provider, which place() checks before both.
    hui::gfx::Font noto_fallback;
    hui::ui::FontRef noto_fallback_ref;
    if (!load_font(renderer, "noto-fallback.huifont", &noto_fallback, &noto_fallback_ref))
    {
        hui::sys::log("[alquran] fatal: fallback font init failed: %s",
                      noto_fallback.error().c_str());
        hui::sys::park();
    }
    regular.set_fallback(&noto_fallback, noto_fallback_ref.texture);
    semibold.set_fallback(&noto_fallback, noto_fallback_ref.texture);
    display_font.set_fallback(&noto_fallback, noto_fallback_ref.texture);
    mono.set_fallback(&noto_fallback, noto_fallback_ref.texture);

    // The Showcase Quran's own face (owner 2026-12-18): a second copy of the
    // base (Inter) font whose complex shaper App::init replaces with the
    // Amiri provider, so the Showcase verse draws in Amiri while the Mushaf
    // keeps Hafs. Non-fatal: a failed second load just leaves the Showcase on
    // the shared Hafs stack.
    hui::gfx::Font showcase_base;
    hui::ui::FontRef showcase_font;
    const bool showcase_font_ok =
        load_font(renderer, "inter-regular.huifont", &showcase_base, &showcase_font);
    if (!showcase_font_ok)
        hui::sys::log("[alquran] showcase font face unavailable — Hafs carries the Showcase");

    // Arabic comes from the bundled Uthmani face (KFGQPC HafsEx1) through
    // the app's ComplexText provider, which App::init wires onto every
    // font; the console's own fonts cover nothing the provider lacks.

    hui::ps5::Pad pad;
    pad.open();
    hui::InputTracker tracker;
    hui::audio::Mixer mixer;
    hui::ps5::AudioOut audio_out;
    hui::audio::SoundBank sounds;
    const auto bank = sounds.load(std::string(kAssets) + "/audio/sfx");
    hui::sys::log("[alquran] sounds files=%d rejected=%d", bank.files, bank.rejected);

    // The store's folder must exist before the open: a cold start has no
    // user.db yet, and SQLite will not create a missing parent directory.
    hui::save::ensure_directory(kDataRoot);

    alquran::App app;
    std::string error;
    if (!app.init(std::string(kAssets) + "/quran.db", std::string(kDataRoot) + "/user.db", &fonts,
                  &mixer, &error, showcase_font_ok ? &showcase_font : nullptr))
    {
        hui::sys::log("[alquran] fatal: %s", error.c_str());
        hui::sys::park();
    }
    // Logo card (owner 2026-12-18): the bundled RGBA8 raw with its 8-byte
    // w/h header, uploaded once; the home screen draws it in place of the
    // text title. A missing asset leaves the text title as the fallback.
    // (read_file is string-only; std::string carries the bytes as-is.)
    std::string logo;
    if (hui::save::read_file(std::string(kAssets) + "/logo.rgba", &logo, 4u * 1024u * 1024u) &&
        logo.size() > 16u)
    {
        const unsigned char *lb = reinterpret_cast<const unsigned char *>(logo.data());
        std::uint32_t lw =
            static_cast<std::uint32_t>(lb[0]) | (static_cast<std::uint32_t>(lb[1]) << 8) |
            (static_cast<std::uint32_t>(lb[2]) << 16) | (static_cast<std::uint32_t>(lb[3]) << 24);
        std::uint32_t lh =
            static_cast<std::uint32_t>(lb[4]) | (static_cast<std::uint32_t>(lb[5]) << 8) |
            (static_cast<std::uint32_t>(lb[6]) << 16) | (static_cast<std::uint32_t>(lb[7]) << 24);
        if (lw > 0 && lh > 0 && logo.size() >= 8u + static_cast<std::size_t>(lw) * lh * 4u)
        {
            const std::uint32_t tex =
                renderer.batch().create_texture(static_cast<int>(lw), static_cast<int>(lh), lb + 8);
            if (tex != 0)
            {
                app.set_logo_texture(tex, static_cast<int>(lw), static_cast<int>(lh));
                hui::sys::log("[alquran] logo %ux%u uploaded", lw, lh);
            }
        }
    }
    // The mixer's stream slots are attached while App::init wires the
    // recitation player; start the audio thread only after that, the order
    // the kit's mixer asks for.
    audio_out.start(mixer);

    // The frame loop: read every controller sample of the frame, accumulate
    // its edges, update, play what was asked for, draw, present. Animation
    // time is frame-start to frame-start and clamped, so a hitch never
    // teleports the motion.
    hui::PadSample samples[64];
    std::int64_t last_frame_start = hui::sys::monotonic_us();
    std::uint64_t frames = 0;
    double seconds = 0.0;
    bool splash_released = false;
    for (;;)
    {
        const std::int64_t now = hui::sys::monotonic_us();
        float dt = frames == 0 ? 1.0f / 60.0f : static_cast<float>(now - last_frame_start) / 1e6f;
        last_frame_start = now;
        if (dt > 0.05f)
            dt = 0.05f;
        seconds += dt;

        // Stall attribution: time every phase of the frame. The app's
        // watchdog says a frame was long; this says which phase spent it
        // (observed 2026-12-13: multi-second freezes with no app-level
        // culprit — pad, update, cues, draw and present are each timed so
        // the next report lands on the blocking call, not a guess).
        const std::int64_t t_frame = now;
        const std::size_t count = pad.read(samples);
        const std::int64_t t_pad = hui::sys::monotonic_us();
        const hui::InputFrame input = tracker.update(
            std::span<const hui::PadSample>(samples, count), static_cast<std::uint64_t>(now));
        const std::int64_t t_tracker = hui::sys::monotonic_us();

        hui::ui::Feedback feedback;
        app.update(input, dt, feedback);
        const std::int64_t t_update = hui::sys::monotonic_us();
        for (const hui::audio::CueEvent &event : feedback.cues)
            sounds.play(mixer, event.set, event);
        if (feedback.rumble_strength > 0.0f)
            pad.rumble(feedback.rumble_strength, feedback.rumble_seconds);
        const std::int64_t t_cues = hui::sys::monotonic_us();

        hui::ui::Canvas canvas{app.list(), fonts, 0, static_cast<float>(seconds)};
        app.draw(canvas, static_cast<float>(seconds));
        const std::int64_t t_draw = hui::sys::monotonic_us();

        renderer.begin();
        renderer.backdrop(app.backdrop(static_cast<float>(seconds)));
        renderer.draw(app.list());
        renderer.present(0, display.width(), display.height());
        display.swap();
        const std::int64_t t_present = hui::sys::monotonic_us();

        const std::int64_t work_us = t_present - t_frame;
        if (work_us > 150000)
        {
            // Jitter forensics (owner 2026-12-18): the four candidate
            // culprits beside the phase split, so the next session's log
            // names the blocking call instead of leaving a guess.
            const long long j_lock = app.dbg_rec_lock_us();
            const long long j_tot = app.dbg_rec_total_us();
            const long long j_pub = app.dbg_video_publish_us();
            const long long j_pre = app.dbg_preshape_us();
            // Draw-side split (2026-12-19 residual): the ShowcaseVideo::draw
            // step and the GL upload inside it — the rest of draw= is the
            // draw-list build (or preemption the timers cannot see).
            const long long j_vid = app.dbg_video_draw_us();
            const long long j_upl = app.dbg_video_upload_us();
            // Boot-epoch ms (same clock as the worker's [t=] lines) so a
            // stall and the worker events around it can be placed on one
            // timeline when hunting a periodic hitch.
            const long long j_t = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now().time_since_epoch())
                                      .count();
            hui::sys::log("[main] stall breakdown: t=%lld ms  total=%lld ms  pad=%lld  "
                          "tracker=%lld  "
                          "update=%lld  cues=%lld  draw=%lld  present=%lld  "
                          "rec_lock=%lld  rec_tot=%lld  vid_pub=%lld  pre=%lld  "
                          "vid=%lld  upl=%lld",
                          j_t, static_cast<long long>(work_us / 1000),
                          static_cast<long long>((t_pad - t_frame) / 1000),
                          static_cast<long long>((t_tracker - t_pad) / 1000),
                          static_cast<long long>((t_update - t_tracker) / 1000),
                          static_cast<long long>((t_cues - t_update) / 1000),
                          static_cast<long long>((t_draw - t_cues) / 1000),
                          static_cast<long long>((t_present - t_draw) / 1000), j_lock, j_tot, j_pub,
                          j_pre, j_vid, j_upl);
            // The log stream is buffered now (runtime_shims.c); freeze
            // evidence must reach the volume even if the next frame dies.
            std::fflush(stdout);
            // Same evidence to the unbuffered diag file: short sessions lose
            // the buffered log with its buffer.
            alquran::write_diag("stall t=%lld total=%lld draw=%lld present=%lld upl=%lld "
                                "vid_pub=%lld vid=%lld",
                                j_t, static_cast<long long>(work_us / 1000),
                                static_cast<long long>((t_draw - t_cues) / 1000),
                                static_cast<long long>((t_present - t_draw) / 1000), j_upl, j_pub,
                                j_vid);
        }

        // 5 s frame-cadence window: sub-150 ms judder never trips the stall
        // watchdog, so the window max turns "it stutters" into a number.
        static long long win_start_us = 0;
        static long long win_max_us = 0;
        if (win_start_us == 0)
            win_start_us = now;
        if (work_us > win_max_us)
            win_max_us = work_us;
        if (now - win_start_us >= 5000000)
        {
            alquran::write_diag("5s window: max frame %lld ms", win_max_us / 1000);
            win_start_us = now;
            win_max_us = 0;
        }

        // The launch picture stays until the first frame is on screen.
        if (!splash_released)
        {
            hui::sys::hide_splash_screen();
            splash_released = true;
        }
        ++frames;
    }
}