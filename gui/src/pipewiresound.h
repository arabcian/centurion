#pragma once
// What the computer plays, or the microphone, read straight from PipeWire. The samples wait in a ring until the window draws its next frame,
// so listening does not wake it. The link to the output is passive: it does not keep the sound card awake.
// One to the microphone cannot be: nothing else would start it.
#include "lightingframes.h"
#include "soundring.h"
#include <QObject>
#include <QSocketNotifier>
#include <atomic>
#include <bit>
#include <functional>
#include <memory>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

class PipeWireSound : public QObject {
public:
    /// The stream is set up; sound comes as soon as something plays.
    std::function<void()> ready;
    /// Something plays again (after listenFor()).
    std::function<void()> heard;
    std::function<void()> ended;

    ~PipeWireSound() override {
        if (started_) pw_thread_loop_stop(loop_);
        if (stream_) pw_stream_destroy(stream_);
        if (core_) pw_core_disconnect(core_);
        if (context_) pw_context_destroy(context_);
        if (loop_) pw_thread_loop_destroy(loop_);
        delete notifier_;
        if (wake_ >= 0) close(wake_);
    }

    bool start(bool microphone) {
        static const bool initialized = [] { pw_init(nullptr, nullptr); return true; }();
        (void)initialized;
        wake_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (wake_ < 0) return false;
        notifier_ = new QSocketNotifier(wake_, QSocketNotifier::Read);
        connect(notifier_, &QSocketNotifier::activated, this, [this] {
            uint64_t count;
            if (read(wake_, &count, sizeof count) != sizeof count) return;
            auto callback = heard;
            callback();
        });
        loop_ = pw_thread_loop_new("centurion-sound", nullptr);
        if (!loop_) return false;
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (!context_) return false;
        core_ = pw_context_connect(context_, nullptr, 0);
        if (!core_) return false;
        // The latency is a wish for the whole graph: 1024 samples is PipeWire's own default. Asking for less, as
        // parec does, would wake the sound card and every player more often.
        stream_ = pw_stream_new(core_, "Centurion keyboard", pw_properties_new(
            PW_KEY_APP_NAME, "Centurion", PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
            PW_KEY_MEDIA_ROLE, "Music", PW_KEY_STREAM_CAPTURE_SINK, microphone ? "false" : "true",
            PW_KEY_NODE_PASSIVE, microphone ? "false" : "true", PW_KEY_NODE_LATENCY, "1024/48000", nullptr));
        if (!stream_) return false;
        events_.version = PW_VERSION_STREAM_EVENTS;
        events_.state_changed = [](void *data, pw_stream_state, pw_stream_state state, const char *) {
            auto *self = static_cast<PipeWireSound *>(data);
            if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
                QMetaObject::invokeMethod(self, [self] {
                    if (std::exchange(self->over_, true)) return;
                    auto callback = self->ended;
                    callback();
                }, Qt::QueuedConnection);
            else if ((state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING) && !std::exchange(self->up_, true))
                QMetaObject::invokeMethod(self, [self] {
                    if (self->over_) return;
                    auto callback = self->ready;
                    callback();
                }, Qt::QueuedConnection);
        };
        events_.process = [](void *data) { static_cast<PipeWireSound *>(data)->process(); };
        pw_stream_add_listener(stream_, &listener_, &events_, this);
        alignas(8) uint8_t storage[1024];
        spa_pod_builder builder{};
        spa_pod_builder_init(&builder, storage, sizeof storage);
        spa_audio_info_raw info{};
        info.format = SPA_AUDIO_FORMAT_S16_LE;
        info.rate = lighting::AudioRate;
        info.channels = lighting::AudioChannels;
        info.position[0] = SPA_AUDIO_CHANNEL_FL;
        info.position[1] = SPA_AUDIO_CHANNEL_FR;
        const spa_pod *format = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info);
        const auto flags = pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS);
        if (!format || pw_stream_connect(stream_, PW_DIRECTION_INPUT, PW_ID_ANY, flags, &format, 1) < 0) return false;
        started_ = pw_thread_loop_start(loop_) == 0;
        return started_;
    }

    QByteArray take() { return ring_.take(lighting::AudioRate / 4); }
    /// Calls heard() once, at the next sample louder than `gate`; 0 = no longer.
    void listenFor(int gate) { gate_.store(gate, std::memory_order_relaxed); }

private:
    // Runs on PipeWire's real-time thread: no lock, no memory, no Qt.
    void process() {
        pw_buffer *buffer = pw_stream_dequeue_buffer(stream_);
        if (!buffer) return;
        if (buffer->buffer->n_datas) {
            const spa_data &data = buffer->buffer->datas[0];
            if (data.data && data.chunk && data.chunk->offset <= data.maxsize) {
                const auto bytes = std::min(data.chunk->size, data.maxsize - data.chunk->offset);
                const char *pcm = static_cast<const char *>(data.data) + data.chunk->offset;
                ring_.write(pcm, bytes / lighting::SoundRing::SampleBytes);
                if (const int gate = gate_.load(std::memory_order_relaxed);
                    gate && lighting::audible(pcm, bytes, gate) && gate_.exchange(0, std::memory_order_relaxed)) {
                    const uint64_t one = 1;
                    [[maybe_unused]] const auto written = write(wake_, &one, sizeof one);
                }
            }
        }
        pw_stream_queue_buffer(stream_, buffer);
    }

    static_assert(lighting::AudioSampleBytes == lighting::SoundRing::SampleBytes && std::endian::native == std::endian::little);
    lighting::SoundRing ring_;
    std::atomic<int> gate_{0};
    int wake_ = -1;
    QSocketNotifier *notifier_ = nullptr;
    pw_thread_loop *loop_ = nullptr;
    pw_context *context_ = nullptr;
    pw_core *core_ = nullptr;
    pw_stream *stream_ = nullptr;
    pw_stream_events events_{};
    spa_hook listener_{};
    bool started_ = false;
    bool up_ = false;    // on PipeWire's thread
    bool over_ = false;  // on this object's thread
};
