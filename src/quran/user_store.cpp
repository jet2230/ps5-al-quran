// Al-Quran - The reader's own state: preferences, bookmarks, history.
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "quran/user_store.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace alquran
{

namespace
{

struct Stmt
{
    sqlite3_stmt *stmt = nullptr;

    ~Stmt()
    {
        if (stmt != nullptr)
            sqlite3_finalize(stmt);
    }

    bool prepare(sqlite3 *db, const char *sql)
    {
        return sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK;
    }

    int step()
    {
        return sqlite3_step(stmt);
    }
};

std::string text(sqlite3_stmt *stmt, int column)
{
    const auto *value = sqlite3_column_text(stmt, column);
    return value != nullptr ? reinterpret_cast<const char *>(value) : std::string();
}

int number(sqlite3_stmt *stmt, int column)
{
    return sqlite3_column_int(stmt, column);
}

void run(sqlite3 *db, const char *sql)
{
    char *message = nullptr;
    sqlite3_exec(db, sql, nullptr, nullptr, &message);
    sqlite3_free(message);
}

} // namespace

bool UserStore::open(const std::string &path, std::string *error)
{
    const int opened = sqlite3_open_v2(path.c_str(), &db_,
                                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    if (opened != SQLITE_OK)
    {
        if (error != nullptr)
            *error = db_ != nullptr ? sqlite3_errmsg(db_) : "cannot open the user store";
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    run(db_,
        "CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS bookmarks (sura INTEGER NOT NULL, aya INTEGER NOT NULL,"
        " saved INTEGER NOT NULL, PRIMARY KEY (sura, aya));"
        "CREATE TABLE IF NOT EXISTS history (id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " sura INTEGER NOT NULL, aya INTEGER NOT NULL, seen INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_history_seen ON history (seen);");
    // Verse navigation writes constantly; the SQLite defaults (rollback
    // journal, synchronous=FULL) fsync per insert, and on the sandbox
    // filesystem that stalled the UI thread during fast scrolling. WAL +
    // NORMAL drop the per-commit flushes; a filesystem that cannot do WAL
    // simply keeps the rollback journal (journal_mode reports what it got).
    run(db_, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;");
    Stmt counter;
    if (counter.prepare(db_, "SELECT COALESCE(MAX(saved), 0) + 1 FROM bookmarks"))
    {
        counter.step();
        next_saved_ = static_cast<std::int64_t>(number(counter.stmt, 0));
    }
    if (counter.prepare(db_, "SELECT COALESCE(MAX(seen), 0) + 1 FROM history"))
    {
        counter.step();
        next_seen_ = static_cast<std::int64_t>(number(counter.stmt, 0));
    }
    load_bookmarks();
    load_history();
    return true;
}

void UserStore::close()
{
    if (db_ != nullptr)
    {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    bookmarks_.clear();
    history_.clear();
}

std::string UserStore::get_setting(const std::string &key, const std::string &fallback) const
{
    Stmt stmt;
    if (!stmt.prepare(db_, "SELECT value FROM settings WHERE key = ?"))
        return fallback;
    sqlite3_bind_text(stmt.stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    if (stmt.step() != SQLITE_ROW)
        return fallback;
    return text(stmt.stmt, 0);
}

void UserStore::set_setting(const std::string &key, const std::string &value)
{
    Stmt stmt;
    if (!stmt.prepare(db_, "INSERT INTO settings (key, value) VALUES (?, ?) "
                           "ON CONFLICT (key) DO UPDATE SET value = excluded.value"))
        return;
    sqlite3_bind_text(stmt.stmt, 1, key.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.stmt, 2, value.c_str(), -1, SQLITE_TRANSIENT);
    stmt.step();
}

int UserStore::last_sura() const
{
    Stmt stmt;
    if (!stmt.prepare(db_, "SELECT sura FROM history ORDER BY seen DESC LIMIT 1"))
        return 1;
    return stmt.step() == SQLITE_ROW ? number(stmt.stmt, 0) : 1;
}

int UserStore::last_aya() const
{
    Stmt stmt;
    if (!stmt.prepare(db_, "SELECT aya FROM history ORDER BY seen DESC LIMIT 1"))
        return 1;
    return stmt.step() == SQLITE_ROW ? number(stmt.stmt, 0) : 1;
}

void UserStore::set_last_position(int sura, int aya)
{
    record_history(sura, aya);
}

void UserStore::load_bookmarks()
{
    bookmarks_.clear();
    Stmt stmt;
    if (!stmt.prepare(db_, "SELECT sura, aya FROM bookmarks ORDER BY saved"))
        return;
    while (stmt.step() == SQLITE_ROW)
        bookmarks_.push_back({number(stmt.stmt, 0), number(stmt.stmt, 1)});
}

void UserStore::load_history()
{
    history_.clear();
    Stmt stmt;
    if (!stmt.prepare(db_, "SELECT sura, aya FROM history ORDER BY seen DESC LIMIT 64"))
        return;
    while (stmt.step() == SQLITE_ROW)
        history_.push_back({number(stmt.stmt, 0), number(stmt.stmt, 1)});
    // The store keeps the newest 64; the vector promises the newest last.
    std::reverse(history_.begin(), history_.end());
    // The visit log grows with every verse the reader steps through; keep
    // only what the newest screen can ever show.
    Stmt prune;
    if (prune.prepare(db_, "DELETE FROM history WHERE seen <= (SELECT MIN(seen) FROM "
                           "(SELECT seen FROM history ORDER BY seen DESC LIMIT 64))"))
        prune.step();
}

bool UserStore::is_bookmarked(int sura, int aya) const
{
    for (const Bookmark &bookmark : bookmarks_)
        if (bookmark.sura == sura && bookmark.aya == aya)
            return true;
    return false;
}

bool UserStore::toggle_bookmark(int sura, int aya)
{
    const bool was = is_bookmarked(sura, aya);
    Stmt stmt;
    if (was)
    {
        if (!stmt.prepare(db_, "DELETE FROM bookmarks WHERE sura = ? AND aya = ?"))
            return was;
        sqlite3_bind_int(stmt.stmt, 1, sura);
        sqlite3_bind_int(stmt.stmt, 2, aya);
        stmt.step();
        bookmarks_.erase(std::remove_if(bookmarks_.begin(), bookmarks_.end(),
                                        [sura, aya](const Bookmark &bookmark) {
                                            return bookmark.sura == sura && bookmark.aya == aya;
                                        }),
                         bookmarks_.end());
    }
    else
    {
        if (!stmt.prepare(db_, "INSERT INTO bookmarks (sura, aya, saved) VALUES (?, ?, ?)"))
            return was;
        sqlite3_bind_int(stmt.stmt, 1, sura);
        sqlite3_bind_int(stmt.stmt, 2, aya);
        sqlite3_bind_int64(stmt.stmt, 3, next_saved_);
        stmt.step();
        bookmarks_.push_back({sura, aya});
        ++next_saved_;
    }
    return !was;
}

void UserStore::record_history(int sura, int aya)
{
    Stmt stmt;
    if (!stmt.prepare(db_, "INSERT INTO history (sura, aya, seen) VALUES (?, ?, ?)"))
        return;
    sqlite3_bind_int(stmt.stmt, 1, sura);
    sqlite3_bind_int(stmt.stmt, 2, aya);
    sqlite3_bind_int64(stmt.stmt, 3, next_seen_);
    stmt.step();
    ++next_seen_;
    // Keep the in-memory list as the most recent positions, for the home
    // screen's "Continue Reading" and the history screen.
    history_.erase(std::remove_if(history_.begin(), history_.end(),
                                  [sura, aya](const Bookmark &entry) {
                                      return entry.sura == sura && entry.aya == aya;
                                  }),
                   history_.end());
    // The newest position is the last one, as the history promises.
    history_.push_back(Bookmark{sura, aya});
    if (history_.size() > 64)
        history_.erase(history_.begin());
}

} // namespace alquran