// SPDX-License-Identifier: GPL-3.0-or-later
// The volume keys (SPEC-076).
//
// The volume belongs to the system, and the launcher and other apps change it too. So the app keeps no level of
// its own: every press asks for the level as it is now, and goes from there to the next step of the scale. A level
// between two steps, left by something else, is thereby brought back onto the scale.
#include "spz/volume.h"

namespace spz {

namespace {

VolumeOutcome failed() {
    VolumeOutcome outcome;
    outcome.notice = "MSG_VOLUME_FAILED";
    return outcome;
}

VolumeOutcome shown(int level, bool muted) {
    VolumeOutcome outcome;
    outcome.notice = "MSG_VOLUME";
    outcome.level = level;
    outcome.muted = muted;
    return outcome;
}

}  // namespace

VolumeOutcome press_volume_key(SystemVolume* volume, VolumeKey key) {
    if (volume == nullptr) return failed();
    int level = 0;
    bool muted = false;
    if (!volume->get(&level, &muted)) return failed();
    if (level < 0) level = 0;
    if (level > 100) level = 100;

    if (key == VolumeKey::Mute) {
        // What the toggle led to is known without asking again: one question fewer on the quick worker,
        // whose job must stay within SPEC-022's 2 s (A12).
        if (!volume->toggle_mute()) return failed();
        return shown(level, !muted);
    }

    // The nearest step in the direction of the key: from 42 %, that is 45 % or 40 %.
    int target = level;
    if (key == VolumeKey::Up) {
        target = (level / kVolumeStep + 1) * kVolumeStep;
        if (target > 100) target = 100;
    } else {
        target = ((level + kVolumeStep - 1) / kVolumeStep - 1) * kVolumeStep;
        if (target < 0) target = 0;
    }
    if (target == level) return shown(level, muted);   // already at the end: nothing to set
    if (!volume->set(target)) return failed();
    return shown(target, muted);
}

}  // namespace spz
