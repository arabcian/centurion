#pragma once
// The newest sound, handed from the thread of the sound server to the window without a lock: the writer never waits and
// never wakes anybody, the reader takes what is new when it draws a frame. Old samples are overwritten.
#include <QByteArray>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>

namespace lighting {

class SoundRing {
public:
    /// One stereo sample, two 16 bit channels.
    static constexpr quint64 SampleBytes = 4;
    /// A third of a second at 48 kHz.
    static constexpr quint64 Capacity = 1 << 14;

    /// The writer: `samples` stereo samples.
    void write(const char *pcm, quint64 samples) {
        if (samples > Capacity) pcm += (samples - Capacity) * SampleBytes, samples = Capacity;
        const quint64 at = written_.load(std::memory_order_relaxed);
        // Said before the first sample changes, so that the reader can tell which ones may be new already.
        writing_.store(at + samples, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (quint64 i = 0; i < samples; ++i) {
            quint32 sample;
            std::memcpy(&sample, pcm + i * SampleBytes, SampleBytes);
            samples_[(at + i) % Capacity].store(sample, std::memory_order_relaxed);
        }
        written_.store(at + samples, std::memory_order_release);
    }

    /// The reader: everything written since the last call, at most the newest `most` samples.
    QByteArray take(quint64 most) {
        const quint64 end = written_.load(std::memory_order_acquire);
        quint64 begin = std::max(read_, end - std::min({end, most, Capacity}));
        read_ = end;
        QByteArray pcm(qsizetype((end - begin) * SampleBytes), Qt::Uninitialized);
        for (quint64 i = begin; i < end; ++i) {
            const quint32 sample = samples_[i % Capacity].load(std::memory_order_relaxed);
            std::memcpy(pcm.data() + (i - begin) * SampleBytes, &sample, SampleBytes);
        }
        // What the writer has reached again meanwhile is no longer what was asked for.
        std::atomic_thread_fence(std::memory_order_acquire);
        const quint64 writing = writing_.load(std::memory_order_relaxed);
        if (const quint64 oldest = writing - std::min(writing, Capacity); oldest > begin)
            pcm.remove(0, qsizetype((std::min(oldest, end) - begin) * SampleBytes));
        return pcm;
    }

private:
    std::array<std::atomic<quint32>, Capacity> samples_{};
    std::atomic<quint64> written_{0}, writing_{0};
    quint64 read_ = 0;
};

/// Below this SoundEar hears silence: 0.0012 of full scale.
inline constexpr int SilenceGate = 39;

/// Whether any of these 16 bit samples is louder than `gate`.
inline bool audible(const char *pcm, qsizetype bytes, int gate = SilenceGate) {
    int loudest = 0;
    for (qsizetype i = 0; i + 1 < bytes; i += 2) {
        qint16 sample;
        std::memcpy(&sample, pcm + i, sizeof sample);
        loudest = std::max(loudest, sample < 0 ? -int(sample) : int(sample));
    }
    return loudest > gate;
}

} // namespace lighting
