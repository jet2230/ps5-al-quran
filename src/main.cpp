// Al-Quran - Application entry point: the display, the fonts, the
// controller, the audio and the frame loop that drives the screens.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/app.hpp"
#include "audio/cues.hpp"
#include "audio/mixer.hpp"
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
                  &mixer, &error))
    {
        hui::sys::log("[alquran] fatal: %s", error.c_str());
        hui::sys::park();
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
        float dt = frames == 0 ? 1.0f / 60.0f
                               : static_cast<float>(now - last_frame_start) / 1e6f;
        last_frame_start = now;
        if (dt > 0.05f)
            dt = 0.05f;
        seconds += dt;

        const std::size_t count = pad.read(samples);
        const hui::InputFrame input =
            tracker.update(std::span<const hui::PadSample>(samples, count),
                           static_cast<std::uint64_t>(now));

        hui::ui::Feedback feedback;
        app.update(input, dt, feedback);
        for (const hui::audio::CueEvent &event : feedback.cues)
            sounds.play(mixer, event.set, event);
        if (feedback.rumble_strength > 0.0f)
            pad.rumble(feedback.rumble_strength, feedback.rumble_seconds);

        hui::ui::Canvas canvas{app.list(), fonts, 0, static_cast<float>(seconds)};
        app.draw(canvas, static_cast<float>(seconds));

        renderer.begin();
        renderer.backdrop(app.backdrop(static_cast<float>(seconds)));
        renderer.draw(app.list());
        renderer.present(0, display.width(), display.height());
        display.swap();

        // The launch picture stays until the first frame is on screen.
        if (!splash_released)
        {
            hui::sys::hide_splash_screen();
            splash_released = true;
        }
        ++frames;
    }
}