// Al-Quran - The application: screens, navigation and the reader's state.
// Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
// Copyright (C) 2026 Al-Quran contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "app/connectivity.hpp"
#include "app/languages.hpp"
#include "app/palette.hpp"
#include "app/reading.hpp"
#include "app/recitation.hpp"
#include "app/self_update.h"
#include "app/showcase_video.hpp"
#include "app/sync_pack.hpp"
#include "app/themes.hpp"
#include "app/updater.hpp"
#include "app/uthmani_text.hpp"
#include "audio/cues.hpp"
#include "audio/mixer.hpp"
#include "core/input.hpp"
#include "gfx/draw_list.hpp"
#include "gfx/renderer.hpp"
#include "quran/db.hpp"
#include "quran/search.hpp"
#include "quran/user_store.hpp"
#include "ui/components/component.hpp"
#include "ui/components/dialog.hpp"
#include "ui/components/keyboard.hpp"
#include "ui/components/list.hpp"
#include "ui/components/progress.hpp"
#include "ui/components/search_field.hpp"
#include "ui/components/sheet.hpp"
#include "ui/feedback.hpp"
#include "ui/fonts.hpp"
#include "ui/glyphs.hpp"
#include "ui/theme.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace alquran
{

// Owns every screen and routes the controller to the one that has focus.
// The kit's components own their own motion, sound and focus; this class
// owns which screen is up, what the reader has saved, and the theme that
// follows the reader's choice.
class App
{
  public:
    // Opens the bundled Quran database and the reader's store, applies the
    // saved preferences and builds every screen. *error says what failed.
    bool init(const std::string &db_path, const std::string &store_path,
              const hui::ui::Fonts *fonts, hui::audio::Mixer *mixer, std::string *error,
              hui::ui::FontRef *showcase_font = nullptr);

    // Jitter forensics (owner 2026-12-18): the uniform 159-160 ms stall
    // flood's update/draw phases bloat together, so the log prints the
    // candidate culprits beside it: recitation lock-wait, recitation total,
    // video publish convert, and the verse pre-shape.
    long long dbg_rec_lock_us() const;
    long long dbg_rec_total_us() const;
    long long dbg_video_publish_us() const;
    // Draw-side split of the app.draw phase (2026-12-19 residual jitter):
    // the whole ShowcaseVideo::draw step, and the GL upload inside it.
    long long dbg_video_draw_us() const;
    long long dbg_video_upload_us() const;
    long long dbg_preshape_us() const
    {
        return dbg_preshape_us_;
    }

    void update(const hui::InputFrame &input, float dt, hui::ui::Feedback &feedback);
    void draw(hui::ui::Canvas &canvas, float time);

    // Logo card upload (owner 2026-12-18), called by main after init.
    void set_logo_texture(std::uint32_t texture, int width, int height);

    // The frame's backdrop, for the owner to hand to the renderer before
    // the draw list is drawn. `time` drives its idle motion.
    hui::gfx::BackdropSpec backdrop(float time) const;

    hui::gfx::DrawList &list()
    {
        return list_;
    }

  private:
    enum class Screen
    {
        kHome,
        kSurahs,
        kJuz,
        kBookmarks,
        kReading,
        kSearch,
        kSettings,
        kReciters,
        kLanguages,
        kThemes,
        kThemeCustom,
        // The showcase (owner 2026-12-17): the Quran recited verse by
        // verse over a cinematic backdrop, with the translation shown
        // underneath by default. The video layer lands with the M1
        // decode port; until then the screen carries the recitation and
        // the verse text over the themed backdrop.
        kShowcase,
    };

    // ---- navigation ----
    void show_home();
    void show_surahs();
    void show_juz();
    void show_bookmarks();
    void show_settings();
    void show_reciters();
    void show_languages();
    void leave_picker(hui::ui::Feedback &feedback);
    void enter_reading(int sura, int aya);
    void leave_reading();
    void show_search();
    void close_search();
    // The theme picker (owner 2026-12-17: "a bunch of different themes"):
    // the presets in one list, Cross on one paints the whole app at once;
    // the Custom row opens the colour editor, where the d-pad's left/right
    // walks curated swatches and every step repaints live.
    void show_themes();
    void show_theme_custom();
    // The showcase screen (owner 2026-12-17: "where is the showcase
    // setting, it should be a option on the main menu"). It keeps its own
    // verse cursor — the Mushaf never moves behind it — and reuses the
    // one RecitationPlayer: Cross plays/pauses, L2/R2 step verses,
    // Square toggles the translation, Circle leaves.
    void show_showcase();
    void showcase_step(int dir);
    // The showcase's draining loading bar (owner 2026-12-18: "decreases in
    // length to indicate the loading of the next bg video"): full when the
    // clip's bring-up starts, empty when its first frame lands. Centred on
    // the entry gate, a thin strip over the frozen frame between clips.
    void draw_showcase_loading_bar(hui::ui::Canvas &canvas, float y);
    // The kit-driven update (owner 2026-12-20): hand the checked release to
    // the self-update kit, report its failure, and draw its modal.
    void start_kit_update(hui::ui::Feedback &feedback);
    void show_update_error(const std::string &reason, hui::ui::Feedback &feedback);
    void draw_update_progress(hui::ui::Canvas &canvas);
    // The quick-menu route: the theme list as a right-edge drawer over the
    // LIVE Mushaf, the way the reciter and language pickers keep the Quran
    // view behind them. Walking the list paints each theme on the real view
    // as it goes; Cross keeps, Circle puts back the theme the sheet opened
    // with.
    void open_theme_sheet(hui::ui::Feedback &feedback);
    void close_theme_sheet(hui::ui::Feedback &feedback);
    void select_theme(const std::string &id);
    void cycle_custom_color(int dir);
    std::string current_theme_name() const;
    int selected_theme_row() const;
    // The quick-settings sheet over the reading screen (Options): a list of
    // live rows whose every change persists and applies at once, while the
    // recitation keeps playing behind it. The sheet itself only wants the
    // back button; everything else is forwarded to the list inside.
    void open_quick_menu(hui::ui::Feedback &feedback);
    void close_quick_menu(hui::ui::Feedback &feedback);
    void apply_quick_row(hui::ui::Event event, hui::ui::Feedback &feedback);
    // The reciters and languages pickers, as right-edge side sheets over the
    // Mushaf: the quick menu (or R3) opens them the way the menu itself
    // opens, and Circle closes the sheet back to the Quran. The Settings
    // route keeps the full-screen picker screens.
    void open_reciter_sheet(hui::ui::Feedback &feedback);
    void close_reciter_sheet(hui::ui::Feedback &feedback);
    void open_lang_sheet(hui::ui::Feedback &feedback);
    void close_lang_sheet(hui::ui::Feedback &feedback);
    // The coloured button-hint strip at the foot of a sheet or the home
    // screen: glyph plus action word, the kit's DualSense face colours.
    // hold_progress (>= 0) fills a ring around the first glyph as a hold
    // accumulates — full means the action fires (home: Circle hold quits).
    void draw_button_hints(hui::ui::Canvas &canvas, const hui::gfx::Rect &area,
                           const hui::ui::Hint *hints, int count, float hold_progress = -1.0f);
    int selected_reciter_index() const;
    int selected_lang_index() const;
    // The language sections insert header rows, so a list row and a registry
    // entry no longer share an index: every focus and value update thinks in
    // registry indices and maps back through these.
    int lang_row_for(int registry_index) const;
    void focus_language_row(int registry_index);
    // The drill-down (owner 2026-12-16: "where i click english then it would
    // go into the english selection"): level 0 lists the languages, Cross on
    // one opens its packs at level 1; these move focus across the levels.
    void focus_active_language();
    void focus_selection_or_language();
    void refocus_language(int keep);
    void enter_language_level(const std::string &lang);
    void leave_language_level();
    // The languages in A-Z order, each with its pack count — the one order
    // behind every level-0 row tag.
    void lang_blocks(std::vector<std::string> *blocks, std::vector<int> *counts) const;
    // The chapter list's LT/RT fast scroll: one clamped step in a direction.
    void scroll_surah_list(int dir);

    // ---- list contents ----
    void rebuild_home();
    void rebuild_surahs();
    void rebuild_juzs();
    void rebuild_bookmarks();
    void rebuild_settings();
    void rebuild_quick();
    void rebuild_reciters();
    void rebuild_languages();
    void rebuild_themes();
    void rebuild_theme_custom();
    // The preview card: a slice of the Mushaf painted in `pal` — real content,
    // real shaping — so a theme or a swatch step shows on the thing itself.
    void draw_theme_preview(hui::ui::Canvas &canvas, const ReadingPalette &pal);
    void style_list(hui::ui::ListView &list, float row_height, float title_size);

    // ---- preferences ----
    void load_settings();
    void persist_settings();
    void apply_settings();
    static const char *arabic_size_label(float size);
    static const char *translation_size_label(float size);
    void cycle_arabic_size();
    void cycle_translation_size();
    void toggle_reduced_motion();
    // Recitation policy: where the queue goes when a verse ends, and the
    // prefetch hint that keeps auto-advance off the network.
    void advance_recitation(int surah, int ayah);
    // Loads the reciter's word-timing pack from the bundle; a missing or
    // malformed file leaves sync_pack_ null and the reader on its estimate.
    void load_sync_pack(const std::string &reciter_id);
    void prefetch_after(int surah, int ayah);

    // ---- reciters & translation languages ----
    // Both are reader choices with their own picker screen. The language
    // list itself is downloaded on demand: the registry (languages.json)
    // lists every Tanzil translation with its pack URL, size and sha256,
    // and a pack downloads only when the reader selects it. The registry
    // fetch and the pack download share one worker thread; the frame thread
    // polls it (poll_lang_job) and applies finished work — loading a pack
    // touches the strings the Mushaf and search read, so that never happens
    // off-thread.
    enum class LangJob : std::uint8_t
    {
        kNone,          // nothing running
        kFetching,      // pulling languages.json
        kDownloading,   // pulling one pack
        kRegistryReady, // the worker published a parsed registry
        kApplied,       // the worker published a verified pack file
        kFailed,        // the worker hit an error; the row offers a retry
    };
    void poll_lang_job();
    void start_lang_fetch();
    void start_lang_download(const LangEntry &entry);
    void select_reciter(std::size_t index);
    void select_language(std::size_t index);
    // Square on a language row with a pack on disk: the confirm dialog,
    // then delete_language_pack removes the file. Bundled entries, rows
    // with nothing on disk and the row mid-download refuse quietly.
    void offer_language_pack_delete(std::size_t index, hui::ui::Feedback &feedback);
    void delete_language_pack(std::size_t index, hui::ui::Feedback &feedback);
    // Clears the active reciter's cached verse audio, verse by verse through
    // the player's own path builder (the cache holds plain mp3 names, no
    // index). Runs at launch when the "Downloaded audio" setting says so.
    void purge_recitation_cache();
    // The offline full-audio download (owner 2026-12-16: "the download is
    // around 1 GB or more, show a progressive download viewer, user should
    // be able to read the quran/stream audio while the download is taking
    // place"): Square on a reciter's row queues that reciter's whole verse
    // set as a download job, or stops it — a running job parks at its next
    // verse boundary, a queued one leaves the queue, and the rest of the
    // queue carries on. Jobs queue up across reciters (owner 2026-12-16:
    // "add a queue if more than 1 reciter is selected for download"). The
    // jobs run on the player's own worker, so the Mushaf, streaming and
    // navigation carry on untouched; the bar, the badge and the row values
    // just follow their counters. Triangle on a row offers to delete that
    // reciter's downloaded audio — a partial job or a finished set alike.
    void toggle_bulk_download(std::size_t index, hui::ui::Feedback &feedback);
    void offer_reciter_audio_delete(std::size_t index, hui::ui::Feedback &feedback);
    void delete_reciter_audio(std::size_t index, hui::ui::Feedback &feedback);
    void poll_bulk(float dt);
    std::string reciter_value_for(std::size_t index) const;
    void sync_cjk_face();
    std::string current_reciter_label() const;
    std::string lang_value_for(const LangEntry &entry) const;
    std::string translation_pack_path(const std::string &file) const;

    QuranDb db_;
    UserStore store_;
    ReadingView reading_;
    std::unique_ptr<UthmaniText> uthmani_;
    std::unique_ptr<RecitationPlayer> recitation_;
    std::unique_ptr<SyncPack> sync_pack_;
    // The reciter's id and the selected translation's id, both persisted;
    // the language's display label is persisted too so the Settings row can
    // show it before the registry has ever been fetched.
    std::string reciter_id_ = "yasser";
    std::string translation_lang_; // "" or "en.sahih": the bundled English
    std::string translation_lang_label_ = "English · Saheeh International";
    // Downloaded packs live next to the user store: they survive app
    // updates, which swap /app0 out from under everything else.
    std::string translations_dir_;
    // The registry's local cache (raw JSON), beside user.db: loaded at init
    // so the picker opens instantly and offline, and rewritten by the fetch
    // worker after every successful pull.
    std::string lang_cache_path_;
    std::vector<LangEntry> lang_entries_;
    bool lang_registry_failed_ = false;
    // Set once the registry has loaded this session. A later open of the
    // picker then refreshes it in the background at most once, so newly
    // published packs appear without the reader waiting on the network.
    bool lang_session_refreshed_ = false;
    // The one language worker. Its state is published with release semantics
    // after the payloads (pending_registry_, lang_job_entry_, lang_job_error_)
    // are written; the frame thread reads them after an acquire load or a
    // join. The progress counters feed the downloading row's percent.
    std::atomic<LangJob> lang_job_{LangJob::kNone};
    std::string lang_job_entry_;
    std::string lang_job_error_;
    std::vector<LangEntry> pending_registry_;
    std::atomic<long long> lang_job_got_{0};
    std::atomic<long long> lang_job_total_{0};
    // Monotonic timestamp of the last download heartbeat (frame thread only):
    // a stalled fetch must still leave a line in the log every ~10 s.
    std::int64_t lang_job_beat_us_ = 0;
    // The entry whose download failed ("" when none): its row offers the
    // retry. Frame thread only.
    std::string lang_job_failed_for_;
    std::thread lang_worker_;
    // The languages screen's download bar: fed from lang_job_got_ /
    // lang_job_total_ while a pack is in flight (owner 2026-12-16: "show a
    // download progress bar").
    hui::ui::ProgressBar lang_progress_;
    // The in-app update checker: GitHub release -> verified zip -> staged
    // rename-swap onto /app0. The settings screen's "Software update" row
    // drives it; a crash mid-apply is resumed at init.
    UpdateManager updater_;
    // Triangle hold detection on the reading screen: tap pauses/resumes,
    // a hold of kTriangleHoldSeconds or more restarts the verse. The hold
    // accumulates per frame while the button is down; the restart latches
    // once per press so one long hold fires a single restart.
    float triangle_hold_ = 0.0f;
    bool triangle_down_ = false;
    bool triangle_restart_fired_ = false;
    // Circle held on the main screen: the hold accumulates and quits the
    // app at kBackHoldSeconds (a tap does nothing — see the home legend).
    float back_hold_ = 0.0f;
    // Frame-stall watchdog: measures the REAL frame time between update()
    // calls — the dt that arrives is clamped to 50 ms in the main loop, so
    // a dt-based check can never fire. The cooldown rate-limits the log so
    // the next stall is attributable from app.log.
    std::int64_t last_frame_us_ = 0;
    float stall_log_cooldown_ = 0.0f;
    // Search (R3 from the reading screen): the kit's standard SearchField +
    // Keyboard — the search form players already know, with its own shortcuts.
    // The provider runs QuranSearch over the whole Mushaf and keeps its
    // priority order as the suggestion order: chapters, juz, pages and verses
    // by number first, then names, then the verses' own text. Cross on the
    // field hands the focus to the keyboard; Done or Circle gives it back;
    // Cross on a suggestion opens that verse.
    QuranSearch search_{&db_};
    std::vector<SearchHit> search_hits_;
    hui::ui::SearchField search_field_;
    hui::ui::Keyboard search_keyboard_;
    bool search_typing_ = false;
    const hui::ui::Fonts *fonts_ = nullptr;

    hui::ui::ListView home_;
    hui::ui::ListView surahs_;
    hui::ui::ListView juz_;
    hui::ui::ListView bookmarks_;
    hui::ui::ListView settings_;
    hui::ui::ListView reciters_;
    hui::ui::ListView languages_;
    // The theme picker and its colour editor (owner 2026-12-17).
    hui::ui::ListView themes_;
    hui::ui::ListView theme_custom_;
    // The quick-settings menu: a right-edge sheet over the Mushaf carrying
    // the reader's live choices (text sizes, translation, theme, repeat,
    // reduced motion). Opened with Options on the reading screen; Options
    // again or Circle closes it.
    hui::ui::Sheet quick_sheet_;
    hui::ui::ListView quick_list_;
    // The picker side sheets: same drawer as the quick menu, opened from it
    // (or R3 on the Mushaf). pending_picker_ queues the sheet that opens
    // once the quick menu has finished sliding out, so the two drawers
    // never overlap.
    hui::ui::Sheet reciter_sheet_;
    hui::ui::Sheet lang_sheet_;
    hui::ui::Sheet theme_sheet_;
    enum class PendingPicker : std::uint8_t
    {
        kNone,
        kReciters,
        kLanguages,
        kThemes
    };
    PendingPicker pending_picker_ = PendingPicker::kNone;
    // The theme the sheet opened with: Circle at the end puts it back. And
    // the custom editor queued behind the sheet's close animation, so the
    // two drawers never overlap.
    std::string theme_sheet_return_id_ = "night";
    bool theme_custom_pending_ = false;
    hui::gfx::DrawList list_;

    Screen screen_ = Screen::kHome;
    Screen return_screen_ = Screen::kHome;
    // Where the reciter/language pickers were opened from: the Mushaf (via
    // the quick menu) or Settings. Circle, and a pick that lands, go back
    // there.
    Screen picker_return_ = Screen::kSettings;
    ReadingPalette palette_ = dark_reading_palette();
    ReadingSettings reading_settings_;
    hui::ui::Theme theme_ = hui::ui::default_theme();
    // The chosen appearance: a preset id ("night", "sepia", …) or "custom".
    // The custom theme's four paints live beside it; the per-slot swatch
    // indices remember where each row stands in its list, and the timer
    // paces the held left/right repeat in the editor.
    std::string theme_id_ = "night";
    CustomTheme custom_theme_;
    int custom_slot_ = 0;
    int custom_slot_idx_[4] = {0, 0, 0, 0};
    float theme_color_timer_ = 0.22f;
    // about_version_ is the running build's contentVersion, shown in the
    // About row instead of a fixed one and carried in the update offer.
    std::string about_version_;
    // The startup update offer: a modal shown once per launch when the
    // background check finds a newer release. "Do not update" persists the
    // suppression (update_prompt_suppressed) and skips future checks; the
    // Software update row in Settings clears it again.
    hui::ui::Dialog update_dialog_;
    bool update_offer_shown_ = false;
    bool update_suppressed_ = false;
    // The kit-driven update flow (owner 2026-12-20, after Prospero Store):
    // the offer dialog stays, but "Update now" hands the release to the
    // self-update kit — a download bar, a five-second countdown, the app
    // closes itself, and the helper posts the system notification once the
    // title is gone. The kit's worker thread does the work; the frame thread
    // polls update_status_, drives the countdown and draws.
    self_update_job update_job_ = {};
    bool update_job_active_ = false;
    bool update_job_cancel_sent_ = false;
    float update_countdown_ = 0.0f;
    self_update_status update_status_ = {};
    hui::ui::ProgressBar update_bar_;
    hui::ui::Dialog update_error_dialog_;
    // The language-pack delete confirm: Square on a language row with a
    // pack on disk opens it; Delete removes the file (and the active
    // translation falls back to the bundled English when its pack goes).
    hui::ui::Dialog lang_delete_dialog_;
    std::size_t lang_delete_index_ = 0;
    // The reciter-audio delete confirm: Triangle on a reciter row with a
    // download (running, queued, paused, failed or finished) opens it;
    // Delete stops the reciter's jobs and wipes its cached audio.
    hui::ui::Dialog audio_delete_dialog_;
    std::size_t audio_delete_index_ = 0;
    // The language screen's quick filter: the touchpad click toggles it and
    // the keyboard's letters narrow the list as they are typed (owner
    // request 2026-12-16). The filter matches id, language and name.
    bool lang_search_active_ = false;
    std::string lang_filter_;
    // The drill-down state: level 0 lists the languages, level 1 the packs
    // of lang_browse_lang_ (owner 2026-12-16).
    int lang_level_ = 0;
    std::string lang_browse_lang_;
    // The chapter list's LT/RT fast scroll: the held direction (0 when
    // neither or both triggers are down) and the seconds until the next
    // repeat step.
    int surah_scroll_dir_ = 0;
    float surah_scroll_timer_ = 0.0f;
    hui::ui::Keyboard lang_search_kb_;
    // "Downloaded audio" setting: keep the recitation cache between sessions
    // (the default), or clear it at launch so fragments never linger.
    bool audio_keep_cache_ = true;
    // The offline full-audio download's viewer: a slim bar in the Mushaf's
    // foot strip while the bulk job runs, fed from the player's counters.
    hui::ui::ProgressBar audio_bulk_progress_;
    // Every verse of the mushaf in order (surah, ayah) — the bulk queue.
    // Built once from the database and stable across sessions, so the
    // player's persisted cursor keeps meaning the same verse.
    std::vector<std::pair<int, int>> bulk_verses_;
    const std::vector<std::pair<int, int>> &bulk_verses();
    // ---- showcase (owner 2026-12-17) ----
    // The showcase's own verse cursor: advance_recitation() branches on
    // screen_ so the Mushaf never moves behind the showcase, and the
    // overlay reads these instead of reading_.sura()/aya().
    int showcase_sura_ = 1;
    int showcase_aya_ = 1;
    // Whether the translation shows under the verse. The owner's spec:
    // shown by default, with a hide option (Square); persisted like the
    // other reading settings.
    bool showcase_translation_ = true;
    // The video backdrop behind the showcase (owner 2026-12-17: "yes of
    // course, thats the whole of this feature"): streams a clip over HTTP
    // range requests and decodes it on the hardware videodec2 on its own
    // worker thread. init() failing (no catalog) leaves the themed gradient
    // carrying the screen, exactly as before the feature.
    ShowcaseVideo showcase_video_;
    // Backdrop mode (owner 2026-12-19: the Siamese Fighting Fish loops
    // behind the main menu; Showcase keeps the catalog walk). sync_backdrop()
    // runs every update tick and only acts on a change, so screen hops cost
    // one start/stop each.
    enum class BgMode : std::uint8_t
    {
        kOff,
        kHomeFish,
        kShowcase,
    };
    BgMode bg_mode_ = BgMode::kOff;
    void sync_backdrop();
    // ---- showcase loading gate + lock (owner 2026-12-18) ----
    // The entry gate: nothing but the loading bar until the clip's first
    // frame is ready (or the gate times out, so a dead catalog never strands
    // the screen). showcase_video_seen_ latches past the first frame, after
    // which the same bar rides the foot as the between-clips transition.
    bool showcase_video_ok_ = false;   // the catalog initialised at launch
    bool showcase_video_seen_ = false; // a frame has arrived this visit
    float showcase_load_s_ = 0.0f;     // seconds on the gate, for the timeout
    // Triangle lock (owner 2026-12-18): a tap locks the screen — every button
    // dead but the Triangle hold that releases it after one second — and the
    // display drops to the Quran (and the translation, when it shows) over
    // the video. No lock survives the trip home. showcase_lock_hint_s_ counts
    // down from the last pad press: while it is positive the locked screen
    // shows the corner unlock hint (owner 2026-12-18).
    bool showcase_locked_ = false;
    float showcase_lock_hold_ = 0.0f;
    float showcase_lock_hint_s_ = 0.0f;
    // ---- showcase internet notice (owner 2026-12-22) ----
    // "if internet is ever disconnected, and the feature can not carry on
    // because of it then the user needs to be informed, then when the
    // internet connection is picked up it let it resume." The probe arms on
    // Showcase entry; the update loop derives the notice from the probe
    // verdict + the recitation's kError + the backdrop's clip_ready (a
    // cached recitation carries on and is never named as paused), nudges
    // both players on the recovery edge, and counts the restored toast.
    ConnectivityProbe connectivity_;
    ConnectivityProbe::Verdict showcase_probe_prev_ = ConnectivityProbe::Verdict::kUnknown;
    bool showcase_video_paused_ = false; // this frame's video claim (draw reads it)
    bool showcase_notice_prev_ = false; // last frame's notice (toast edge)
    float showcase_restored_s_ = 0.0f;  // "Connection restored" toast countdown
    // The bar itself, themed with the app.
    hui::ui::ProgressBar showcase_bar_;
    // The Showcase Quran's own typography (owner 2026-12-18): Amiri through
    // a dedicated provider on a dedicated base font (main.cpp's second Inter
    // load), gold through the palette. Null when the face is missing — the
    // Showcase then draws with the shared Hafs stack.
    std::unique_ptr<UthmaniText> uthmani_showcase_;
    const hui::ui::FontRef *showcase_font_ = nullptr;
    // Logo card (owner 2026-12-18): the bundled RGBA8 upload main creates;
    // drawn on the home screen in place of the text title. Zero when the
    // asset is missing — the text title then returns.
    std::uint32_t logo_texture_ = 0;
    int logo_w_ = 0;
    int logo_h_ = 0;
    // Next-verse pre-shape (owner 2026-12-18: the whole-app hitch at every
    // verse boundary — the switch frame shaped the new verse's words cold on
    // both providers, a 160-210 ms frame). A couple of words per frame during
    // the CURRENT verse's playback fills the shape caches, so the switch frame
    // draws from them.
    void preshape_next_verse();
    std::u32string preshape_run_;
    std::size_t preshape_word_ = 0;
    int preshape_sura_ = 0;
    long long dbg_preshape_us_ = 0;
    int preshape_aya_ = 0;
};

} // namespace alquran