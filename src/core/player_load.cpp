// SPDX-License-Identifier: GPL-3.0-or-later
// The player, chapter two: from a path to sound (SPEC-060, SPEC-063, SPEC-069, SPEC-203).
//
// Loading takes too long for the UI thread, so it is done in three moves:
//
//   load_current()    on the UI thread: writes down everything the work needs in a LoadJob, and posts it
//   run_load()        on the quick worker: reads and checks the file, and gives the tune to the backend
//   loaded_result()   on the UI thread again: takes the LoadResult over, and starts the song
//
// The job is a copy of what it needs because the player, its settings and its listing all belong to the UI
// thread and may change while the worker runs. The one thing the two threads share is the generation, an
// atomic number, which lets a job see that it has been left behind and stop before it disturbs the backend.
#include "spz/player.h"

#include <algorithm>
#include <utility>

#include "spz/md5.h"

namespace spz {

// ---- What goes to the worker, and what comes back ----------------------------------------------------------------

struct Player::LoadJob {
    std::uint64_t generation = 0;
    std::string file;                   // the full path of the file
    std::string path;                   // the entry's path, for the listing
    int subtune = 0;                    // asked for; 0, or one the tune does not have: its default
    EngineChoice choice = EngineChoice::Auto;
    SpeedFactors factors;
    int light_from_chips = 0;
    bool light = false;                 // sidlite for this tune, whatever the setting
    unsigned rate = 48000;
    SidModel model = SidModel::FromTune;
    C64Clock clock = C64Clock::FromTune;
    Roms roms;
    Millis default_ms = 0;
    bool has_listing = false;
    Listing listing;                    // a copy shares the mapping

    // The worker's steps. The first two return false when the load ends with them; the result says how.
    bool read_file(Files* files, Bytes* bytes, LoadResult* result) const;
    bool read_header(const Bytes& bytes, LoadResult* result) const;
    Millis song_length(const Bytes& bytes, int subtune_played) const;
    EngineKind engine_for(int chips) const;
    EngineSettings engine_settings(int chips) const;
};

struct Player::LoadResult {
    std::uint64_t generation = 0;
    bool present = true;                // the file is on the device
    bool listed = false;                // not present: the listing has its path (absent), else it is missing
    std::vector<Millis> listed_lengths;
    bool tune_known = false;
    TuneInfo info;
    int subtune = 0;
    Millis length_ms = 0;
    EngineSettings settings;
    std::string message;                // the failure, if any (SPEC-069)
    bool loaded = false;                // the backend has it
};

// ---- On the UI thread: writing the job down ----------------------------------------------------------------------

void Player::load_current(int subtune) {
    new_generation();
    state_ = PlayerState::Loading;
    message_.clear();
    want_subtune_ = subtune;
    ahead_asked_ = false;

    const LoadJob job = load_job(subtune);
    const Lifetime::Token alive = lifetime_.token();
    const std::shared_ptr<std::atomic<std::uint64_t>> current = generation_shared_;
    Files* files = seams_.files;
    SoundBackend* backend = seams_.backend;
    Executor* ui = seams_.ui;
    seams_.worker->post([this, alive, current, files, backend, ui, job] {
        LoadResult result;
        if (!run_load(job, files, backend, *current, &result)) return;
        ui->post([this, alive, result] {
            if (alive.alive()) loaded_result(result);
        });
    });
    notify();
}

Player::LoadJob Player::load_job(int subtune) const {
    LoadJob job;
    job.generation = generation_;
    job.file = full_path(entry_.path);
    job.path = entry_.path;
    job.subtune = subtune > 0 ? subtune : entry_.subtune;
    if (settings_) {
        job.choice = settings_->engine;
        job.rate = static_cast<unsigned>(settings_->sample_rate);
#if SPZ_PART_FORCE
        job.model = settings_->sid_model;
        job.clock = settings_->clock;
#endif
        job.default_ms = static_cast<Millis>(settings_->default_length_s) * 1000;
    }
#if !SPZ_PART_RATE
    job.rate = 48000;
#endif
    job.factors = factors_;
    job.light_from_chips = light_from_chips_;
    job.light = light_for_tune_;
    job.roms = roms_;
    if (listing_ && listing_->is_open()) {
        job.has_listing = true;
        job.listing = *listing_;
    }
    return job;
}

std::string Player::full_path(const std::string& path) const {
    const std::string file_scheme = "file://";
    if (path.compare(0, file_scheme.size(), file_scheme) == 0) {
        // A tune outside the collection, by its full path (SPEC-170). Anything else, a relative path or one
        // with a control character (a zero byte would end it early), names no file: "" (read as invalid).
        const std::string file = path.substr(file_scheme.size());
        if (file.empty() || file[0] != '/') return "";
        for (const char c : file) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 0x20 || byte == 0x7F) return "";
        }
        return file;
    }
    std::string root = options_.root;
    while (!root.empty() && root.back() == '/') root.pop_back();
    return root + path;
}

// ---- On the quick worker: from the file to the backend -----------------------------------------------------------

// The generation is looked at twice: before the work starts, so that stepping quickly through a list does not
// read every file in it, and before the backend is given the tune, so that it gets none that nobody waits for.
bool Player::run_load(const LoadJob& job, Files* files, SoundBackend* backend,
                      const std::atomic<std::uint64_t>& current, LoadResult* out) {
    if (current.load() != job.generation) return false;
    LoadResult& result = *out;
    result.generation = job.generation;

    Bytes bytes;
    if (!job.read_file(files, &bytes, &result)) return true;
    if (!job.read_header(bytes, &result)) return true;
    result.length_ms = job.song_length(bytes, result.subtune);
    result.settings = job.engine_settings(result.info.chips);
    if (result.info.needs_basic && job.roms.basic.empty()) {
        result.message = "MSG_NEEDS_BASIC";
        return true;
    }

    if (current.load() != job.generation) return false;
    std::string why;
    if (!backend || !backend->load(bytes, result.subtune, result.settings, &why)) {
        result.message = why.empty() ? "MSG_ENGINE_REFUSED" : why;
        return true;
    }
    result.loaded = true;
    return true;
}

// A file that is not there is no failure yet: the listing says whether it can be fetched.
bool Player::LoadJob::read_file(Files* files, Bytes* bytes, LoadResult* result) const {
    if (file.empty()) {                 // a file:// entry that names no full path (full_path)
        result->message = "MSG_INVALID_SID";
        return false;
    }
    const FileStatus status = files ? files->read(file, kTuneSizeLimit, bytes) : FileStatus::NotFound;
    if (status == FileStatus::NotFound) {
        result->present = false;
        ListedTune listed;
        if (has_listing && listing.by_path(path, &listed)) {
            result->listed = true;
            result->listed_lengths = listed.lengths;
        }
        return false;
    }
    if (status != FileStatus::Ok) result->message = "MSG_INVALID_SID";
    return status == FileStatus::Ok;
}

// The file may come from anywhere, so it is checked (SPEC-203) before anything in it is believed.
bool Player::LoadJob::read_header(const Bytes& bytes, LoadResult* result) const {
    result->message = check_tune(bytes);
    if (!result->message.empty()) return false;
    if (!read_tune_info(bytes, &result->info)) {
        result->message = "MSG_INVALID_SID";
        return false;
    }
    result->tune_known = true;
    result->subtune = subtune >= 1 && subtune <= result->info.songs ? subtune : result->info.default_song;
    return true;
}

// SPEC-063: by the file's MD5, never by its path; else the setting.
Millis Player::LoadJob::song_length(const Bytes& bytes, int subtune_played) const {
    ListedTune listed;
    if (has_listing && listing.by_md5(md5_hex(bytes), &listed) &&
        static_cast<std::size_t>(subtune_played) <= listed.lengths.size()) {
        return listed.lengths[static_cast<std::size_t>(subtune_played) - 1];
    }
    return default_ms;
}

EngineSettings Player::LoadJob::engine_settings(int chips) const {
    EngineSettings settings;
    settings.kind = engine_for(chips);
    settings.sample_rate = rate;
    settings.model = model;
    settings.clock = clock;
    settings.kernal = roms.kernal;
    settings.basic = roms.basic;
    settings.chargen = roms.chargen;
    return settings;
}

// What was learnt from the engine falling behind (SPEC-079, player_sound.cpp) comes before the measured speed.
EngineKind Player::LoadJob::engine_for(int chips) const {
    if (light) return EngineKind::Light;
    if (choice == EngineChoice::Auto && light_from_chips > 0 && chips >= light_from_chips) return EngineKind::Light;
    return choose_engine(choice, factors, chips);
}

// ---- Back on the UI thread: taking the result over ---------------------------------------------------------------

void Player::loaded_result(const LoadResult& result) {
    if (result.generation != generation_ || state_ != PlayerState::Loading) {
        // A load that was left behind. If it got as far as the backend, and nothing newer is on its way
        // there, what it loaded is taken away again; but not by a player that another has taken the
        // backend from, whose load may be on its way there (A10).
        if (result.loaded && state_ != PlayerState::Loading && !loaded() && seams_.backend && drives_backend()) {
            seams_.backend->stop();
        }
        return;
    }
    if (!result.present) {
        if (result.listed) absent(result.listed_lengths);
        else missing();
        return;
    }
    if (fetch_in_flight_) give_up_fetches();    // the entry is here: nothing is waited for any more
    ahead_ = Ahead();
    if (result.tune_known) take_tune(result);
    if (!result.message.empty()) {
        fail(result.message);
        return;
    }
    start_song();
}

// A tune whose header was read is shown even when it then fails: its title says which tune it was.
void Player::take_tune(const LoadResult& result) {
    const TuneInfo& info = result.info;
    const EngineSettings& settings = result.settings;
    tune_known_ = true;
    info_ = info;
    subtune_ = result.subtune;
    subtunes_ = info.songs;
    length_ms_ = result.length_ms;
    chips_ = std::max(1, std::min(3, info.chips));
    if (chip_ > chips_) chip_ = 1;
    engine_ = settings.kind;
    sample_rate_ = static_cast<int>(settings.sample_rate);
    // The model and the clock in effect: the forced one, else the header's, else the library's default.
    model_forced_ = settings.model != SidModel::FromTune;
    clock_forced_ = settings.clock != C64Clock::FromTune;
    model_ = model_forced_ ? settings.model : info.model;
    if (model_ == SidModel::FromTune) model_ = SidModel::Mos6581;
    c64_clock_ = clock_forced_ ? settings.clock : info.clock;
    if (c64_clock_ == C64Clock::FromTune) c64_clock_ = C64Clock::Pal;
}

void Player::start_song() {
    length_samples_ =
        length_ms_ > 0 ? static_cast<std::uint64_t>(length_ms_) * static_cast<std::uint64_t>(sample_rate_) / 1000 : 0;
    seams_.backend->set_length(length_samples_);
    send_controls();
    seams_.backend->start();
    state_ = PlayerState::Playing;
    message_.clear();
    forget_failures();
    just_fetched_ = false;
    started(true);
    notify();
}

void Player::started(bool fresh) {
    if (fresh) {
        ahead_asked_ = false;
        slow_seconds_.clear();
    }
    last_underruns_ = seams_.backend->underruns();
    arm_ahead();
#if SPZ_PART_TOO_SLOW
    cancel_timer(&tick_timer_);
    tick_timer_ = timer(1000, &Player::tick);
#endif
}

void Player::paused() {
    cancel_timer(&ahead_timer_);
    cancel_timer(&tick_timer_);
}

}  // namespace spz
