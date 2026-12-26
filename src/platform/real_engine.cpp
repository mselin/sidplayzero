// SPDX-License-Identifier: GPL-3.0-or-later
// The SID engine, by libsidplayfp (SPEC-002, SPEC-067, SPEC-071).
//
// The rule that shapes this file is SPEC-071: the app renders a tune sample for sample as the `sidplayfp` program
// does. That is what makes the sound testable at all, and it depends on more than the settings. The library's state
// also comes from the order in which it was told things, so set_up() takes the program's steps in the program's
// order, and starts from a new player and a new chip emulation for every tune.
//
// The library renders a number of processor cycles, not a number of frames, and so gives a few frames more or less
// than anybody asked for. What is left over waits in `pending` for the next render().
//
// Muting is asked for on any thread, but the library may only be touched by the one that renders. So a request is
// written into atomics, and `asked` counts the requests: render() compares one number to know that there is nothing
// new. The registers go the other way by the same means.
#include "platform/real_engine.h"

#include "spz/player_roms.h"
#include "spz/tune.h"

#include <sidplayfp/SidConfig.h>
#include <sidplayfp/SidTune.h>
#include <sidplayfp/SidTuneInfo.h>
#include <sidplayfp/builders/residfp.h>
#include <sidplayfp/builders/sidlite.h>
#include <sidplayfp/sidbuilder.h>
#include <sidplayfp/sidplayfp.h>
#include <sidplayfp/sidversion.h>
#include <residfp/residfp.h>

#include <algorithm>
#include <atomic>
#include <cstring>

#ifndef SPZ_ENGINE_SANITIZER
#define SPZ_ENGINE_SANITIZER ""
#endif

namespace spz::platform {

namespace {

const int kMaxChips = 3;
const int kVoices = 3;
// The library is run this many cycles at a time, as the `sidplayfp` program runs it.
const unsigned kCyclesPerPlay = 2000;
const int kMostEmptyPlays = 64;           // plays in a row that give no sample before render() returns what it has

#define SPZ_STRINGIFY2(x) #x
#define SPZ_STRINGIFY(x) SPZ_STRINGIFY2(x)
const char kLibraryVersion[] = "libsidplayfp " SPZ_STRINGIFY(LIBSIDPLAYFP_VERSION_MAJ) "." SPZ_STRINGIFY(
    LIBSIDPLAYFP_VERSION_MIN) "." SPZ_STRINGIFY(LIBSIDPLAYFP_VERSION_LEV);
const char kResidfpVersion[] = "libresidfp " SPZ_STRINGIFY(LIBRESIDFP_VERSION_MAJ) "." SPZ_STRINGIFY(
    LIBRESIDFP_VERSION_MIN) "." SPZ_STRINGIFY(LIBRESIDFP_VERSION_LEV);

}  // namespace

// ---- What an engine holds ----------------------------------------------------------------------------------------

struct RealEngine::Impl {
    std::unique_ptr<sidplayfp> player;
    std::unique_ptr<sidbuilder> builder;
    std::unique_ptr<SidTune> tune;
    std::vector<std::uint8_t> kernal, basic, chargen;   // the library keeps pointers to these

    std::vector<short> chunk;     // what one play() and mix() give
    std::vector<short> pending;   // samples rendered and not yet handed out, left and right in turn
    std::size_t pending_at = 0;
    bool loaded = false;
    bool failed = false;

    // Asked for on any thread, taken up by render().
    std::atomic<bool> muted[kMaxChips][kVoices];
    std::atomic<bool> filter[kMaxChips];
    std::atomic<unsigned> asked{0};     // bumped by every change, so render() knows to look
    unsigned applied = 0;

    // Given out on any thread.
    std::atomic<int> chip_count{1};
    std::atomic<std::uint8_t> regs[kMaxChips][Engine::kRegisters];

    Impl() {
        for (int chip = 0; chip < kMaxChips; ++chip) {
            for (int voice = 0; voice < kVoices; ++voice) muted[chip][voice].store(false);
            filter[chip].store(true);
            for (int r = 0; r < Engine::kRegisters; ++r) regs[chip][r].store(0);
        }
    }

    // Loading.
    std::string set_up(const std::vector<std::uint8_t>& file, int subtune, const EngineSettings& settings);
    void take_roms(const EngineSettings& settings);
    SidConfig configuration(const EngineSettings& settings) const;
    void switch_everything_on();
    void drop_player();

    // Rendering.
    void apply_controls();
    std::size_t hand_out(std::int16_t* out, std::size_t frames);
    bool render_more();
    void keep_registers();
};

RealEngine::RealEngine() : impl_(new Impl) {}
RealEngine::~RealEngine() { impl_->drop_player(); }

// The player first: it uses the chips its builder made, and members would otherwise go in the reverse of their
// order, the builder before it.
void RealEngine::Impl::drop_player() {
    if (player) player->load(nullptr);
    player.reset();
    builder.reset();
}

// ---- Loading a tune ----------------------------------------------------------------------------------------------

namespace {

// libsidplayfp 3.1.2 reads two bytes at the start of the tune's C64 data, after the load address when the header has
// none, before it checks that they are there (SidTuneBase::acceptSidTune). A tune with less data than that is
// refused here, before the library reads past its end (SPEC-203's oracle).
bool library_would_read_past_the_end(const std::vector<std::uint8_t>& file) {
    const std::size_t data_offset = (static_cast<std::size_t>(file[6]) << 8) | file[7];
    const bool load_address_in_data = file[8] == 0 && file[9] == 0;
    return file.size() < data_offset + 2 + (load_address_in_data ? 2 : 0);
}

// reSIDfp, with what the `sidplayfp` program sets when it has no configuration file of its own.
std::unique_ptr<sidbuilder> accurate_chips() {
    auto residfp = std::make_unique<ReSIDfpBuilder>("SidPlayZero");
    residfp->combinedWaveformsStrength(SidConfig::AVERAGE);
    residfp->filter6581Range(0.5);
    residfp->filter6581Curve(0.5);
    residfp->filter8580Curve(0.5);
    residfp->enableOld6581caps(false);
    residfp->dacLeakage(1.0);
    residfp->offset6581(1.0);
    residfp->dcbRes(0.0);
    return residfp;
}

}  // namespace

bool RealEngine::load(const std::vector<std::uint8_t>& tune, int subtune, const EngineSettings& settings,
                      std::string* why) {
    Impl& d = *impl_;
    const std::string refused = d.set_up(tune, subtune, settings);
    d.loaded = refused.empty();
    if (d.loaded) return true;
    d.drop_player();
    d.tune.reset();
    if (why) *why = refused;
    return false;
}

// Returns why the tune cannot be played, as a message identifier, or "". The steps are those of the `sidplayfp`
// program, in its order (SPEC-071): the settings, while there is no tune and no chip, so that the tune is first set
// up with a power-on delay of 0; then the tune; then the chip emulation.
std::string RealEngine::Impl::set_up(const std::vector<std::uint8_t>& file, int subtune, const EngineSettings& settings) {
    const std::string refused_by_library = "MSG_ENGINE_REFUSED";
    drop_player();
    loaded = false;
    failed = false;
    pending.clear();
    pending_at = 0;

    // SPEC-203's check, made here too, whoever calls: the library sees only what passes it.
    const std::string refused = check_tune(file);
    if (!refused.empty()) return refused;
    if (library_would_read_past_the_end(file)) return refused_by_library;
    tune.reset(new SidTune(file.data(), static_cast<uint_least32_t>(file.size())));
    if (!tune->getStatus()) return refused_by_library;
    tune->selectSong(subtune > 0 ? static_cast<unsigned>(subtune) : 0u);
    const SidTuneInfo* info = tune->getInfo();
    if (info == nullptr) return refused_by_library;
    take_roms(settings);
    if (info->compatibility() == SidTuneInfo::COMPATIBILITY_BASIC && basic.empty()) return "MSG_NEEDS_BASIC";

    player.reset(new sidplayfp);
    SidConfig config = configuration(settings);
    if (!player->config(config)) return refused_by_library;
    player->setRoms(kernal.empty() ? nullptr : kernal.data(), basic.empty() ? nullptr : basic.data(),
                    chargen.empty() ? nullptr : chargen.data());
    if (!player->load(tune.get())) return refused_by_library;

    if (settings.kind == EngineKind::Accurate) builder = accurate_chips();
    else builder.reset(new SIDLiteBuilder("SidPlayZero"));
    config.sidEmulation = builder.get();
    if (!player->config(config)) return refused_by_library;
    switch_everything_on();

    const int chips = static_cast<int>(player->installedSIDs());
    chip_count.store(std::max(1, std::min(kMaxChips, chips)));
    const int size = player->getBufSize(kCyclesPerPlay);
    chunk.assign(static_cast<std::size_t>(std::max(size, 0)) * 2 + 64, 0);
    pending.reserve(chunk.size() * 2);
    return "";
}

// The ROMs, when set and of the right size (SPEC-068); the player has already checked them.
void RealEngine::Impl::take_roms(const EngineSettings& settings) {
    const auto of_size = [](const std::vector<std::uint8_t>& rom, std::size_t size) {
        return rom.size() == size ? rom : std::vector<std::uint8_t>();
    };
    kernal = of_size(settings.kernal, kKernalRomSize);
    basic = of_size(settings.basic, kBasicRomSize);
    chargen = of_size(settings.chargen, kChargenRomSize);
}

// SPEC-067's settings, with no chip emulation yet.
SidConfig RealEngine::Impl::configuration(const EngineSettings& settings) const {
    SidConfig config = player->config();
    config.frequency = settings.sample_rate;
    config.samplingMethod = SidConfig::RESAMPLE_INTERPOLATE;
    config.powerOnDelay = 0;
    config.ciaModel = SidConfig::MOS6526;
    config.digiBoost = false;
    config.defaultSidModel = settings.model == SidModel::Mos8580 ? SidConfig::MOS8580 : SidConfig::MOS6581;
    config.forceSidModel = settings.model != SidModel::FromTune;
    config.defaultC64Model = settings.clock == C64Clock::Ntsc ? SidConfig::NTSC : SidConfig::PAL;
    config.forceC64Model = settings.clock != C64Clock::FromTune;
    config.sidEmulation = nullptr;
    return config;
}

// A new tune has no voice muted and every filter on (SPEC-074). The mixer is made between the two, as the program
// makes it: it is what the voices are muted in.
void RealEngine::Impl::switch_everything_on() {
    for (int chip = 0; chip < kMaxChips; ++chip) {
        for (int voice = 0; voice < kVoices; ++voice) muted[chip][voice].store(false);
        filter[chip].store(true);
        for (int r = 0; r < Engine::kRegisters; ++r) regs[chip][r].store(0);
    }
    for (unsigned chip = 0; chip < kMaxChips; ++chip) player->filter(chip, true);
    player->initMixer(true);
    for (unsigned chip = 0; chip < kMaxChips; ++chip) {
        for (unsigned voice = 0; voice < kVoices; ++voice) player->mute(chip, voice, false);
    }
    applied = asked.load();
}

// ---- Rendering ---------------------------------------------------------------------------------------------------

std::size_t RealEngine::render(std::int16_t* out, std::size_t frames) {
    Impl& d = *impl_;
    if (!d.loaded || d.failed) return 0;
    d.apply_controls();
    std::size_t done = d.hand_out(out, frames);
    while (done < frames && d.render_more()) done += d.hand_out(out + 2 * done, frames - done);
    d.keep_registers();
    return done;
}

// Gives what is pending, `frames` at most, and returns how many frames that was.
std::size_t RealEngine::Impl::hand_out(std::int16_t* out, std::size_t frames) {
    const std::size_t take = std::min((pending.size() - pending_at) / 2, frames);
    if (take > 0) std::memcpy(out, pending.data() + pending_at, take * 2 * sizeof(std::int16_t));
    pending_at += take * 2;
    return take;
}

// Runs the emulation until it has given some samples, once everything pending has been handed out. False if it
// reports an error, after which this tune gives nothing more, or if it gives nothing for so long that the render
// loop should not wait: what there is goes back, and the next turn asks again (A11).
bool RealEngine::Impl::render_more() {
    pending.clear();
    pending_at = 0;
    for (int empty = 0; empty < kMostEmptyPlays; ++empty) {
        const int samples = player->play(kCyclesPerPlay);
        if (samples < 0) {
            failed = true;
            return false;
        }
        const unsigned mixed = samples == 0 ? 0 : player->mix(chunk.data(), static_cast<unsigned>(samples));
        if (mixed > 0) {
            pending.insert(pending.end(), chunk.begin(), chunk.begin() + mixed);
            return true;
        }
    }
    return false;
}

// ---- What other threads ask for, and what they see ---------------------------------------------------------------

void RealEngine::Impl::apply_controls() {
    const unsigned now = asked.load(std::memory_order_acquire);
    if (now == applied) return;
    applied = now;
    for (unsigned chip = 0; chip < kMaxChips; ++chip) {
        for (unsigned voice = 0; voice < kVoices; ++voice) {
            player->mute(chip, voice, muted[chip][voice].load(std::memory_order_relaxed));
        }
        player->filter(chip, filter[chip].load(std::memory_order_relaxed));
    }
}

void RealEngine::Impl::keep_registers() {
    const int count = chip_count.load(std::memory_order_relaxed);
    std::uint8_t values[Engine::kRegisters];
    for (int chip = 0; chip < count; ++chip) {
        if (!player->getSidStatus(static_cast<unsigned>(chip), values)) continue;
        for (int r = 0; r < Engine::kRegisters; ++r) regs[chip][r].store(values[r], std::memory_order_relaxed);
    }
}

int RealEngine::chips() const { return impl_->chip_count.load(std::memory_order_relaxed); }

void RealEngine::set_muted(int chip, int voice, bool muted) {
    if (chip < 0 || chip >= kMaxChips || voice < 0 || voice >= kVoices) return;
    impl_->muted[chip][voice].store(muted, std::memory_order_relaxed);
    impl_->asked.fetch_add(1, std::memory_order_release);
}

void RealEngine::set_filter(int chip, bool on) {
    if (chip < 0 || chip >= kMaxChips) return;
    impl_->filter[chip].store(on, std::memory_order_relaxed);
    impl_->asked.fetch_add(1, std::memory_order_release);
}

bool RealEngine::registers(int chip, std::uint8_t out[kRegisters]) {
    if (chip < 0 || chip >= chips()) return false;
    for (int r = 0; r < kRegisters; ++r) out[r] = impl_->regs[chip][r].load(std::memory_order_relaxed);
    return true;
}

// ---- What is built in --------------------------------------------------------------------------------------------

const char* engine_library_version() { return kLibraryVersion; }

const char* residfp_library_version() { return kResidfpVersion; }

const char* engine_sanitizer() { return SPZ_ENGINE_SANITIZER; }

}  // namespace spz::platform
