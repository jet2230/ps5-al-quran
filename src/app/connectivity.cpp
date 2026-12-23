// Al-Quran - The Showcase internet-presence probe (owner 2026-12-22).
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/connectivity.hpp"

#include "app/console_tls.hpp"
#include "platform/ps5/system.hpp"

#include <curl/curl.h>

#include <chrono>

namespace alquran
{

// The probe target: the recitation host the app streams its verses from
// (recitation.hpp builds every verse URL under it) — the app's most
// load-bearing network dependency. Any HTTP answer counts as online (even a
// 4xx: the server answered); only a curl-level failure (DNS, connect,
// timeout) means the connection is gone. Verified 2026-12-23: HEAD / answers
// 200 from the home LAN in ~0.15 s.
constexpr const char *kDefaultProbeUrl = "https://everyayah.com/";
// Probe cadence and bounds: short enough that a drop is noticed within a
// few seconds, short timeouts so a dead link cannot stall the thread long.
constexpr int kProbeIntervalSeconds = 5;
constexpr long kProbeConnectTimeoutSeconds = 3;
constexpr long kProbeTimeoutSeconds = 4;

ConnectivityProbe::ConnectivityProbe() = default;

ConnectivityProbe::~ConnectivityProbe()
{
    running_.store(false, std::memory_order_release);
    active_.store(false, std::memory_order_release);
    if (thread_.joinable())
        thread_.join();
}

void ConnectivityProbe::start(const std::string &url)
{
    if (!url.empty())
        url_ = url;
    else if (url_.empty())
        url_ = kDefaultProbeUrl; // first start with no override: probe the recitation host
    verdict_.store(Verdict::kUnknown, std::memory_order_release);
    consecutive_up_.store(0, std::memory_order_relaxed);
    active_.store(true, std::memory_order_release);
    if (!thread_.joinable())
    {
        running_.store(true, std::memory_order_release);
        thread_ = std::thread{[this]
                              { loop(); }};
    }
}

void ConnectivityProbe::stop()
{
    // Disarm only — the thread notices within one interval and parks. A join
    // here could block the frame thread on a curl-bound perform.
    active_.store(false, std::memory_order_release);
}

void ConnectivityProbe::loop()
{
    CURL *curl = curl_easy_init();
    if (curl == nullptr)
    {
        hui::sys::log("[connectivity] probe thread: curl init failed — staying kUnknown");
        running_.store(false, std::memory_order_release);
        return;
    }
    // HEAD only: the answer is the connection, not the body. The console TLS
    // policy (the app's CA bundle + validity correction) rides every handle,
    // exactly like the recitation fetch (recitation.cpp).
    const std::string ca_path = "/app0/assets/certs/cacert.pem";
    curl_easy_setopt(curl, CURLOPT_URL, url_.c_str());
    curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kProbeConnectTimeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, kProbeTimeoutSeconds);
    // A fresh handshake per probe: a pooled keep-alive connection can die
    // with the link and report a failure the live network would not — the
    // verdict must reflect NOW, not the pool's memory.
    curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
    // Carry the SAME console TLS setup as the recitation fetch (recitation.cpp
    // fetch_to_tmp), which streams fine on hardware. VERIFYPEER must be off:
    // curl re-checks the stored verify result after the handshake and fails
    // the transfer even when the console TLS callback overrides the console's
    // broken validity clock (host-proven; see console_tls.cpp). Left at its
    // default (on) with no CAINFO, the probe died with CURLE_SSL_CACERT_BADFILE
    // (77) while the recitation streamed — a false "offline". Chain, trust and
    // hostname stay enforced by the callback; only the broken validity clock is
    // replaced by the app's own. IPRESOLVE V4: the sandbox has no IPv6 route,
    // so an AAAA lookup never answers. NOSIGNAL: the probe runs off the frame
    // thread and must not raise SIGALRM for its timeouts.
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CAINFO, ca_path.c_str());
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_CTX_FUNCTION, console_tls::ssl_ctx_callback);
    curl_easy_setopt(curl, CURLOPT_SSL_CTX_DATA, &ca_path);

    while (running_.load(std::memory_order_acquire))
    {
        if (!active_.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        const CURLcode rc = curl_easy_perform(curl);
        if (rc == CURLE_OK)
        {
            const int up = consecutive_up_.fetch_add(1, std::memory_order_acq_rel) + 1;
            if (up >= 2)
                verdict_.store(Verdict::kOnline, std::memory_order_release);
        }
        else
        {
            consecutive_up_.store(0, std::memory_order_relaxed);
            verdict_.store(Verdict::kOffline, std::memory_order_release);
            hui::sys::log("[connectivity] probe failed (%d) — offline", static_cast<int>(rc));
        }
        // The cadence runs in 1 s steps so disarming (and the destructor)
        // lands fast.
        for (int i = 0; i < kProbeIntervalSeconds; ++i)
        {
            if (!running_.load(std::memory_order_acquire))
                break;
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    curl_easy_cleanup(curl);
    running_.store(false, std::memory_order_release);
}

} // namespace alquran