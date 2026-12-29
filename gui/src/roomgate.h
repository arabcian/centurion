#pragma once
// A microphone is never silent. What does not stand out from the noise of the room is taken out, so that the effects
// rest in a quiet room instead of dancing to its hum.
#include <QByteArray>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace lighting {

class RoomGate {
public:
    /// Stereo samples of 16 bit at 48 kHz, looked at in pieces of 10 ms.
    static constexpr qsizetype Piece = 480 * 4;

    void clean(QByteArray &pcm) {
        for (qsizetype at = 0; at < pcm.size(); at += Piece) {
            const qsizetype bytes = std::min(Piece, pcm.size() - at);
            char *piece = pcm.data() + at;
            const double loud = height(piece, bytes);
            // The quietest moments are the room. They count at once, a louder room only slowly.
            if (bytes == Piece) floor_ = std::clamp(loud, Quietest, std::min(Loudest, floor_ * Rise));
            open_ = loud > threshold() ? Hold : std::max(0, open_ - 1);
            if (!open_) std::memset(piece, 0, size_t(bytes));
        }
    }
    /// What stands out from the room, 0..1 of full scale.
    double threshold() const { return 4 * floor_; }

private:
    // Half the way between the highest and the lowest sample: a microphone's constant offset is no sound.
    static double height(const char *pcm, qsizetype bytes) {
        int low = 32767, high = -32768;
        for (qsizetype i = 0; i + 1 < bytes; i += 2) {
            qint16 sample;
            std::memcpy(&sample, pcm + i, sizeof sample);
            low = std::min<int>(low, sample), high = std::max<int>(high, sample);
        }
        return high < low ? 0 : (high - low) / 65536.0;
    }

    static constexpr double Quietest = 0.0005, Loudest = 0.01;
    static constexpr double Rise = 1.00035;  // twice as loud after 20 seconds
    static constexpr int Hold = 20;          // pieces that stay open after the last sound: 0.2 s
    double floor_ = 0.002;
    int open_ = 0;
};

} // namespace lighting
