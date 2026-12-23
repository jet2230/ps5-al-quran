// Al-Quran - The Showcase internet-presence probe (owner 2026-12-22).
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Lightweight internet-presence probe for the Showcase screen. The owner's
// ask (2026-12-22): "if internet is ever disconnected, and the feature can
// not carry on because of it then the user needs to be informed, then when
// the internet connection is picked up it let it resume." One worker thread
// HEADs a known endpoint every few seconds while the screen is open; the
// app reads the verdict per frame through atomics — the frame thread never
// blocks on the network.
//
// Hysteresis keeps the notice honest in both directions: one failed probe
// demotes to kOffline (a drop is reported fast), two consecutive successes
// promote to kOnline (a flaky link does not flicker the notice off and on).
// kUnknown means "no verdict yet" — the app treats it as no information, so
// a launch with internet up never shows a false notice while the first
// probes are still in flight.
//
// The thread is spawned on the first start() and lives until the destructor;
// stop() only DISARMS it (joining a curl-bound thread from the frame thread
// could stall it for seconds, so the join happens at teardown only).
// Device-only (curl + the console TLS policy) — no host tests by design,
// like the video/reader modules.

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace alquran
{

class ConnectivityProbe
{
  public:
    enum class Verdict : std::int8_t
    {
        kUnknown = 0, // no completed probe since start()
        kOnline,      // two consecutive probes answered
        kOffline,     // the last probe failed
    };

    ConnectivityProbe();
    ~ConnectivityProbe();
    ConnectivityProbe(const ConnectivityProbe &) = delete;
    ConnectivityProbe &operator=(const ConnectivityProbe &) = delete;

    // Arms the probe against `url` (empty = the default recitation host) and
    // resets the verdict to kUnknown. Idempotent while already active. The
    // url is read before the thread spawns on the first start(); later calls
    // only re-arm (the app always probes the default).
    void start(const std::string &url = {});
    // Disarms the probe: the thread winds down on its own (within one
    // interval) and the verdict freezes at its last value. Frame-thread safe.
    void stop();
    // True while armed (the screen that owns the notice is open).
    bool active() const
    {
        return active_.load(std::memory_order_acquire);
    }
    Verdict verdict() const
    {
        return static_cast<Verdict>(verdict_.load(std::memory_order_acquire));
    }
    bool offline() const
    {
        return verdict() == Verdict::kOffline;
    }
    bool online() const
    {
        return verdict() == Verdict::kOnline;
    }

  private:
    void loop();

    std::thread thread_;
    std::atomic<bool> running_{false}; // thread lifetime; the destructor joins
    std::atomic<bool> active_{false}; // armed while the screen is open
    std::atomic<Verdict> verdict_{Verdict::kUnknown};
    std::atomic<int> consecutive_up_{0};
    std::string url_; // written before the spawn, read-only after
};

} // namespace alquran