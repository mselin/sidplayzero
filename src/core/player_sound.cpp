// SPDX-License-Identifier: GPL-3.0-or-later
// The player, chapter four: how the tune sounds while it plays (SPEC-066, SPEC-074, SPEC-079).
//
// Two things are chosen for a tune rather than set for good: which voices and filters are heard, and the
// lighter engine when the accurate one cannot keep up. Both hold for as long as the player stays with the tune,
// across its subtunes and a restart, and reset_tune_choices() ends both when another tune becomes current.
//
// Each part of this chapter can be left out of a build (SPEC-115); its keys then do nothing.
#include "spz/player.h"

#include <algorithm>

namespace spz {

void Player::reset_tune_choices() {
    for (int chip = 0; chip < 3; ++chip) {
        filter_on_[chip] = true;
        for (int voice = 0; voice < 3; ++voice) muted_[chip][voice] = false;
    }
    chip_ = 1;
    light_for_tune_ = false;
    acted_slow_ = false;
    offer_until_ = -1;
    slow_seconds_.clear();
}

// ---- Voices and filters (SPEC-074) -------------------------------------------------------------------------------

void Player::toggle_voice(int voice) {
#if SPZ_PART_VOICES
    if (!loaded() || voice < 1 || voice > 3) return;
    bool& muted = muted_[chip_ - 1][voice - 1];
    muted = !muted;
    if (seams_.backend->can().mute) seams_.backend->set_muted(chip_ - 1, voice - 1, muted);
    controls_sent_ = true;
    notify();
#else
    (void)voice;
#endif
}

void Player::toggle_filter() {
#if SPZ_PART_VOICES
    if (!loaded()) return;
    bool& on = filter_on_[chip_ - 1];
    on = !on;
    if (seams_.backend->can().filter) seams_.backend->set_filter(chip_ - 1, on);
    controls_sent_ = true;
    notify();
#endif
}

void Player::next_chip() {
#if SPZ_PART_VOICES
    if (!tune_known_ || chips_ <= 1) return;
    chip_ = chip_ % chips_ + 1;
    notify();
#endif
}

// A load puts everything on again in the backend, so what is off is said again after each. Nothing is said
// when nothing is off and nothing was: most tunes are played without these keys.
void Player::send_controls() {
#if SPZ_PART_VOICES
    bool off = false;
    for (int chip = 0; chip < chips_; ++chip) {
        off = off || !filter_on_[chip];
        for (int voice = 0; voice < 3; ++voice) off = off || muted_[chip][voice];
    }
    if (!off && !controls_sent_) return;
    const BackendAbilities can = seams_.backend->can();
    for (int chip = 0; chip < chips_; ++chip) {
        if (can.mute) {
            for (int voice = 0; voice < 3; ++voice) seams_.backend->set_muted(chip, voice, muted_[chip][voice]);
        }
        if (can.filter) seams_.backend->set_filter(chip, filter_on_[chip]);
    }
    controls_sent_ = off;
#endif
}

// ---- Playing fast while a key is held (SPEC-066) -----------------------------------------------------------------

void Player::set_skip(bool on) {
#if SPZ_PART_SKIP
    if (on == skipping_) return;
    if (on && state_ != PlayerState::Playing) return;
    if (!seams_.backend->can().skip) return;
    skipping_ = on;
    seams_.backend->set_skip(on);
#else
    (void)on;
#endif
}

// ---- When the engine cannot keep up (SPEC-079) -------------------------------------------------------------------

// The backend counts underruns: the moments when the sound card wanted samples that were not ready. One alone
// means little, as anything else on the device can cause it. So once a second it is noted whether the count has
// risen, and only kSlowSeconds such seconds within kSlowWindowMs are taken to be the engine's fault.
void Player::tick() {
    tick_timer_ = 0;
#if SPZ_PART_TOO_SLOW
    if (state_ != PlayerState::Playing) return;
    const std::uint64_t underruns = seams_.backend->underruns();
    const Millis now = seams_.clock->now_ms();
    if (underruns > last_underruns_) slow_seconds_.push_back(now);
    last_underruns_ = underruns;
    slow_seconds_.erase(std::remove_if(slow_seconds_.begin(), slow_seconds_.end(),
                                       [now](Millis at) { return at < now - kSlowWindowMs; }),
                        slow_seconds_.end());
    const std::uint64_t generation = generation_;
    if (!acted_slow_ && static_cast<int>(slow_seconds_.size()) >= kSlowSeconds) too_slow();
    if (generation == generation_ && state_ == PlayerState::Playing && tick_timer_ == 0) {
        tick_timer_ = timer(1000, &Player::tick);
    }
#endif
}

// Acted on once for a tune. What is done depends on who chose the accurate engine. The app did: it changes its
// mind, and remembers for how many chips. The user did: the light one is offered, with the L key. When the
// light engine is what fell behind, there is nothing left to try.
void Player::too_slow() {
    acted_slow_ = true;
    slow_seconds_.clear();
    const EngineChoice choice = settings_ ? settings_->engine : EngineChoice::Auto;
    if (engine_ == EngineKind::Accurate && choice == EngineChoice::Auto) {
        light_from_chips_ = light_from_chips_ == 0 ? chips_ : std::min(light_from_chips_, chips_);
        notice("MSG_SWITCHED_LIGHT");
        reload_light();
    } else if (engine_ == EngineKind::Accurate) {
        notice("MSG_TOO_HEAVY");
        offer_until_ = seams_.clock->now_ms() + kLightOfferMs;
    } else {
        notice("MSG_CANNOT_KEEP_UP");
    }
}

void Player::use_light_engine() {
#if SPZ_PART_TOO_SLOW
    if (state_ != PlayerState::Playing || offer_until_ < 0 || seams_.clock->now_ms() >= offer_until_) return;
    reload_light();
#endif
}

void Player::reload_light() {
    light_for_tune_ = true;
    offer_until_ = -1;
    unload();
    load_current(subtune_);
}

}  // namespace spz
