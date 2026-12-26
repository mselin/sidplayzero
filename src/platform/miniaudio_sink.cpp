// SPDX-License-Identifier: GPL-3.0-or-later
// Sound through miniaudio (SPEC-005), and noticing when it is gone (SPEC-078, FIND-041).
//
// A stream can end from the other side at any time, and the sink has two duties then: to say so once, and to be able
// to close what is left without waiting for anybody. miniaudio does neither by itself when a PulseAudio server goes
// away, so both are seen to here.
//
// Nothing outlives a stream: the connection to the server is made by open() and ended by close(). Keeping it would
// save a few milliseconds for each stream, and would leave the app with a dead connection after the server was
// started anew.
#include "platform/miniaudio_sink.h"

#include <dlfcn.h>

#include <atomic>
#include <cstring>
#include <mutex>

#include "miniaudio.h"
#include "platform/audio_guard.h"

namespace spz::platform {

struct MiniaudioSink::Impl {
    Output output;
    ma_context context;     // the connection to the sound server; it lives as long as the stream
    ma_device device;
    bool device_open = false;
    Pull pull;
    std::atomic<bool> closing{false};
    std::mutex lost_mutex;              // guards `lost` against on_device_lost(); never taken by the callback
    std::function<void()> lost;
    std::atomic<bool> lost_reported{false};

    static void data(ma_device* device, void* out, const void*, ma_uint32 frames) {
        auto* self = static_cast<Impl*>(device->pUserData);
        AudioCallbackScope inside;
        self->pull(static_cast<std::int16_t*>(out), frames);
    }

    static void notified(const ma_device_notification* notification) {
        auto* self = static_cast<Impl*>(notification->pDevice->pUserData);
        if (self == nullptr || self->closing.load()) return;
        const bool gone = notification->type == ma_device_notification_type_stopped ||
                          notification->type == ma_device_notification_type_rerouted;
        if (gone) self->report_lost();
    }

    // Tells of the loss, once for each stream.
    void report_lost() {
        if (lost_reported.exchange(true)) return;
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lock(lost_mutex);
            fn = lost;
        }
        if (fn) fn();
    }

    // miniaudio does not notice that the PulseAudio server is gone: its thread sleeps until the server asks
    // for more sound, which never happens. libpulse does notice, and says so by the state of the stream. It
    // says it on that same thread, so this is set before the stream starts, while the thread is idle.
    void watch_pulse_stream() {
        using StateChanged = void (*)(void* stream, void* self);
        using SetStateCallback = void (*)(void* stream, StateChanged fn, void* self);
        if (context.backend != ma_backend_pulseaudio) return;
        const auto set_callback =
            reinterpret_cast<SetStateCallback>(dlsym(context.pulse.pulseSO, "pa_stream_set_state_callback"));
        if (set_callback != nullptr) set_callback(device.pulse.pStreamPlayback, &Impl::pulse_stream_changed, this);
    }

    static void pulse_stream_changed(void* stream, void* user) {
        constexpr int kFailed = 3;       // PA_STREAM_FAILED
        constexpr int kTerminated = 4;   // PA_STREAM_TERMINATED
        auto* self = static_cast<Impl*>(user);
        if (self->closing.load()) return;
        const auto state_of = reinterpret_cast<int (*)(const void*)>(self->context.pulse.pa_stream_get_state);
        const int state = state_of(stream);
        if (state == kFailed || state == kTerminated) self->report_lost();
    }

    bool start_context() {
        ma_context_config config = ma_context_config_init();
        config.pulse.pApplicationName = "SidPlayZero";
        ma_result result;
        if (output == Output::Null) {
            const ma_backend backends[] = {ma_backend_null};
            result = ma_context_init(backends, 1, &config, &context);
        } else {
            const ma_backend backends[] = {ma_backend_pulseaudio, ma_backend_alsa};
            result = ma_context_init(backends, 2, &config, &context);
        }
        return result == MA_SUCCESS;
    }
};

MiniaudioSink::MiniaudioSink(Output output) : impl_(new Impl) { impl_->output = output; }

MiniaudioSink::~MiniaudioSink() { close(); }

bool MiniaudioSink::open(unsigned sample_rate, Pull pull) {
    close();
    Impl& d = *impl_;
    if (!d.start_context()) return false;
    d.pull = std::move(pull);
    d.closing.store(false);
    d.lost_reported.store(false);
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_s16;
    config.playback.channels = 2;
    config.sampleRate = sample_rate;
    config.dataCallback = &Impl::data;
    config.notificationCallback = &Impl::notified;
    config.pUserData = &d;
    config.noPreSilencedOutputBuffer = MA_TRUE;   // the pull fills every frame it is asked for
    config.noClip = MA_TRUE;
    if (ma_device_init(&d.context, &config, &d.device) != MA_SUCCESS) {
        ma_context_uninit(&d.context);
        return false;
    }
    d.device_open = true;
    d.watch_pulse_stream();
    if (ma_device_start(&d.device) != MA_SUCCESS) {
        close();
        return false;
    }
    return true;
}

void MiniaudioSink::close() {
    Impl& d = *impl_;
    if (!d.device_open) return;
    d.closing.store(true);
    // Stopping wakes miniaudio's thread, which ma_device_uninit() alone does not: it would wait for that thread
    // for ever if the server that should wake it is gone (FIND-041).
    ma_device_stop(&d.device);
    ma_device_uninit(&d.device);
    ma_context_uninit(&d.context);
    d.device_open = false;
}

void MiniaudioSink::on_device_lost(std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(impl_->lost_mutex);
    impl_->lost = std::move(fn);
}

std::string MiniaudioSink::backend_name() const {
    if (!impl_->device_open) return "";
    switch (impl_->context.backend) {
        case ma_backend_pulseaudio: return "PulseAudio";
        case ma_backend_alsa: return "ALSA";
        case ma_backend_null: return "null";
        default: return "other";
    }
}

unsigned MiniaudioSink::opened_rate() const {
    if (!impl_->device_open) return 0;
    return impl_->device.playback.internalSampleRate;
}

std::string MiniaudioSink::opened_format() const {
    if (!impl_->device_open) return "";
    std::string format;
    switch (impl_->device.playback.internalFormat) {
        case ma_format_u8: format = "u8"; break;
        case ma_format_s16: format = "s16"; break;
        case ma_format_s24: format = "s24"; break;
        case ma_format_s32: format = "s32"; break;
        case ma_format_f32: format = "f32"; break;
        default: format = "unknown"; break;
    }
    const ma_uint32 channels = impl_->device.playback.internalChannels;
    if (channels == 1) return format + " mono";
    if (channels == 2) return format + " stereo";
    return format + " " + std::to_string(channels) + " channels";
}

}  // namespace spz::platform
