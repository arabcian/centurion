#pragma once

#include "screenpicture.h"
#include <QImage>
#include <QObject>
#include <functional>
#include <mutex>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <fcntl.h>

// Read only the portal-provided remote and node. No default system connection.
// PipeWire callbacks run on the loop thread. Only small, owned pictures (screenPicture) cross to Qt.
class PipeWireCapture final : public QObject {
public:
    /// More pictures a second than this are not asked for: no keyboard shows them. The desktop leaves out the ones between
    /// before it copies the screen, and still sends the last one of a change (KWin, Mutter, Hyprland and wlroots do).
    static constexpr uint32_t MostFrames = 40;

    std::function<void(const QImage &)> frame;
    std::function<void()> ended;

    ~PipeWireCapture() override {
        if (started_) pw_thread_loop_stop(loop_);
        if (stream_) pw_stream_destroy(stream_);
        if (core_) pw_core_disconnect(core_);
        if (context_) pw_context_destroy(context_);
        if (loop_) pw_thread_loop_destroy(loop_);
    }

    bool start(int remote, uint32_t node) {
        static const bool initialized = [] { pw_init(nullptr, nullptr); return true; }();
        (void)initialized;
        loop_ = pw_thread_loop_new("centurion-screen", nullptr);
        if (!loop_) return false;
        context_ = pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0);
        if (!context_) return false;
        const int fd = fcntl(remote, F_DUPFD_CLOEXEC, 3);
        if (fd < 0) return false;
        core_ = pw_context_connect_fd(context_, fd, nullptr, 0);
        if (!core_) return false;
        stream_ = pw_stream_new(core_, "Centurion keyboard", nullptr);
        if (!stream_) return false;
        events_.version = PW_VERSION_STREAM_EVENTS;
        events_.state_changed = [](void *data, pw_stream_state, pw_stream_state state, const char *) {
            auto *self = static_cast<PipeWireCapture *>(data);
            if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
                QMetaObject::invokeMethod(self, [self] { auto callback = self->ended; callback(); }, Qt::QueuedConnection);
        };
        events_.param_changed = [](void *data, uint32_t id, const spa_pod *param) {
            if (id != SPA_PARAM_Format) return;
            auto &format = static_cast<PipeWireCapture *>(data)->format_;
            format = {};
            if (param && spa_format_video_raw_parse(param, &format) < 0) format = {};
        };
        events_.process = [](void *data) { static_cast<PipeWireCapture *>(data)->process(); };
        pw_stream_add_listener(stream_, &listener_, &events_, this);
        alignas(8) uint8_t storage[1024];
        // PipeWire's own C macros use compound literals and statement expressions.
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc99-extensions"
#pragma clang diagnostic ignored "-Wgnu-statement-expression-from-macro-expansion"
#endif
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof storage);
        const spa_rectangle preferred{1920, 1080}, minimum{1, 1}, maximum{32768, 32768};
        const spa_fraction anyRate{0, 1}, slowest{1, 1}, fastest{MostFrames, 1};
        const auto *format = static_cast<const spa_pod *>(spa_pod_builder_add_object(&builder,
            SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&preferred, &minimum, &maximum),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&anyRate),
            SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(&fastest, &slowest, &fastest),
            SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA)));
#ifdef __clang__
#pragma clang diagnostic pop
#endif
        const auto flags = pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS);
        if (!format || pw_stream_connect(stream_, PW_DIRECTION_INPUT, node, flags, &format, 1) < 0) return false;
        started_ = pw_thread_loop_start(loop_) == 0;
        return started_;
    }

private:
    void process() {
        pw_buffer *buffer = pw_stream_dequeue_buffer(stream_);
        if (!buffer) return;
        if (buffer->buffer->n_datas) copyFrame(buffer->buffer->datas[0]);
        pw_stream_queue_buffer(stream_, buffer);
    }

    void copyFrame(const spa_data &data) {
        const auto [width, height] = format_.size;
        if (!data.data || !data.chunk || !width || !height || width > 32768 || height > 32768) return;
        const auto &chunk = *data.chunk;
        if (chunk.stride < int(width * 4) || chunk.offset >= data.maxsize) return;
        const uint64_t bytes = uint64_t(height - 1) * chunk.stride + width * 4;
        if (bytes > chunk.size || bytes > data.maxsize - chunk.offset) return;
        const bool rgb = format_.format == SPA_VIDEO_FORMAT_RGBx || format_.format == SPA_VIDEO_FORMAT_RGBA;
        const QImage source(static_cast<const uchar *>(data.data) + chunk.offset, width, height,
                            chunk.stride, rgb ? QImage::Format_RGBX8888 : QImage::Format_RGB32);
        QImage picture = lighting::screenPicture(source);
        if (picture.isNull()) return;
        {
            // While Qt has not taken the last one yet, this one takes its place: the end of a change is never lost.
            const std::lock_guard guard(lock_);
            const bool waiting = !newest_.isNull();
            newest_.swap(picture);
            if (waiting) return;
        }
        QMetaObject::invokeMethod(this, [this] {
            QImage picture;
            {
                const std::lock_guard guard(lock_);
                newest_.swap(picture);
            }
            auto deliver = frame;
            deliver(picture);
        }, Qt::QueuedConnection);
    }

    pw_thread_loop *loop_ = nullptr;
    pw_context *context_ = nullptr;
    pw_core *core_ = nullptr;
    pw_stream *stream_ = nullptr;
    pw_stream_events events_{};
    spa_hook listener_{};
    spa_video_info_raw format_{};
    std::mutex lock_;
    QImage newest_;  // not delivered yet; under lock_
    bool started_ = false;
};
