// Al-Quran - The reader's own state: preferences, bookmarks, history.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct sqlite3;

namespace alquran
{

// One saved verse.
struct Bookmark
{
    int sura = 0;
    int aya = 0;
};

// Everything the reader changes lives here, in the title's writable storage,
// apart from the immutable Quran database that ships with the application.
// The database is opened read-write and created on first launch; every write
// is small and immediate, and none of it happens on a frame budget that
// matters (a bookmark or a preference change is a user action, not a tick).
class UserStore
{
  public:
    bool open(const std::string &path, std::string *error);
    void close();
    bool is_open() const
    {
        return db_ != nullptr;
    }

    // Preferences as strings; the callers parse them.
    std::string get_setting(const std::string &key, const std::string &fallback) const;
    void set_setting(const std::string &key, const std::string &value);

    // The last position read: surah and ayah, or 1:1 when never saved.
    int last_sura() const;
    int last_aya() const;
    void set_last_position(int sura, int aya);

    bool is_bookmarked(int sura, int aya) const;
    // Adds or removes the verse; returns whether it is bookmarked afterwards.
    bool toggle_bookmark(int sura, int aya);
    // Bookmarks in the order they were saved.
    const std::vector<Bookmark> &bookmarks() const
    {
        return bookmarks_;
    }

    // Notes where the reader has been, most recent last. The reading screen
    // calls this when it opens a position, so history survives restarts.
    void record_history(int sura, int aya);
    const std::vector<Bookmark> &history() const
    {
        return history_;
    }

  private:
    void load_bookmarks();
    void load_history();

    sqlite3 *db_ = nullptr;
    std::vector<Bookmark> bookmarks_;
    std::vector<Bookmark> history_;
    // Monotonic ordering keys: a size-derived one collides after deletions.
    std::int64_t next_saved_ = 1;
    std::int64_t next_seen_ = 1;
};

} // namespace alquran