// Al-Quran - The in-app update checker: compares the installed contentVersion
// against the repository's latest GitHub release, downloads the store zip,
// verifies its sha256, unpacks it into a staging folder and applies it with
// rename-swaps (the running title keeps its mapped image; the new one lands
// on the next launch). Pure helpers live in update_info/release_info/
// zip_extract so the host tests cover them without a console.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace alquran
{

class UpdateManager
{
  public:
    enum class State : std::uint8_t
    {
        kIdle,            // never checked this session
        kChecking,        // fetching the release
        kUpToDate,        // the installed version is the latest
        kUpdateAvailable, // check() found a newer release; nothing downloaded
        kDownloading,     // the zip is streaming in (progress_percent)
        kVerifying,       // sha256 check
        kUnpacking,       // extracting into the staging folder
        kApplying,        // rename-swapping onto the app folder
        kApplied,         // done; the restart runs it
        kError,           // last_error() says why; start() retries
    };

    UpdateManager() = default;
    ~UpdateManager();
    UpdateManager(const UpdateManager &) = delete;
    UpdateManager &operator=(const UpdateManager &) = delete;

    // Completes an apply a previous session died mid-way through (the
    // staging folder survived). A no-op when nothing is staged. Call from
    // App::init before the first frame; it is file work only, no network.
    void resume_staged_apply();

    // Starts check -> download -> verify -> unpack -> apply on a worker
    // thread. A no-op while a run is in flight and while an applied update
    // awaits the restart.
    void start();

    // Check only: fetches the latest release and stops at kUpdateAvailable
    // when it is newer, without downloading anything. The startup offer
    // uses this; "Update now" then calls start() for the full flow. The
    // same guards apply: a no-op while a run is in flight or an applied
    // update awaits the restart.
    void check();

    State state() const
    {
        return state_.load(std::memory_order_acquire);
    }

    // 0-100 while downloading, -1 otherwise.
    int progress_percent() const;

    // The settings row's value: what the user sees next to "Software
    // update". Never empty once a check has run.
    std::string status_text() const;

    // The failure reason for kError (also logged); empty otherwise.
    std::string last_error() const;

    // The newer release tag a check() found (kUpdateAvailable); empty
    // otherwise. The startup offer shows it in its body.
    std::string available_tag() const;

    // The newer release's download coordinates (kUpdateAvailable): what the
    // self-update kit's offer needs — the asset's URL, its sha256 hex and its
    // size in bytes. Empty/0 when no check has found a newer release.
    std::string available_asset_url() const;
    std::string available_digest() const;
    long long available_size() const;

    // Clears what an older build's in-process apply path left staged (the
    // kit and the helper replaced it). Call from App::init before the first
    // frame: file work only, no network.
    void discard_staging();

  private:
    struct DownloadCounts
    {
        std::atomic<long long> written{0};
        long long total = 0;
    };

    void run();
    // start() and check() share this: the state guard, the reset and the
    // worker spawn. check_only stops run() at the version comparison.
    void begin_run(bool check_only);
    void fail(const std::string &message);
    void set_state(State state, const std::string &status);
    // Copies one staged file onto the app folder (atomic write). `rel` is
    // the target-relative path ("eboot.bin", "assets/..."). False with a
    // message in *error.
    bool apply_one(const std::string &staging_root, const std::string &rel, std::string *error);
    // The whole staged tree onto /app0, driven by the archive's entry list
    // (directory listing returns nothing under /app0, so the manifest is the
    // inventory): folders and everything but the markers first, then
    // eboot.bin, then sce_sys/param.json -- the version declaration is the
    // last thing that changes, so an interrupted apply never looks ready.
    // `top` is the archive's single top-level folder ("" when entries sit at
    // its root). False with a message in *error.
    bool apply_staged(const std::vector<std::string> &entries, const std::string &top,
                      std::string *error);

    std::atomic<State> state_{State::kIdle};
    // Set by the destructor so a long transfer or apply aborts instead of
    // holding app exit: the curl xfer callback and the apply loop both poll
    // it, and the worker's join then returns at once.
    std::atomic<bool> stopping_{false};
    // The worker's live counters; written by the download thread, read by
    // the frame thread through progress_percent(). `total` is set once
    // before the worker starts and never changes while it runs.
    DownloadCounts counts_;
    // True when the running worker is a check() (stops at
    // kUpdateAvailable) rather than a full start() run. Set before the
    // worker spawns; the worker is the only reader.
    std::atomic<bool> check_only_{false};
    mutable std::mutex mutex_;
    std::string status_ = "Check now";
    std::string last_error_;
    std::string available_tag_;
    // The same release's download coordinates, kept for the kit offer.
    std::string available_asset_url_;
    std::string available_digest_;
    long long available_size_ = 0;
    std::thread worker_;
};

} // namespace alquran