#pragma once
// Reads the NVIDIA driver (NVML, and NvAPI for the hotspot and memory temperatures) away from the window's thread.
#include "nvml.h"

#include <QObject>
#include <QString>

#include <atomic>
#include <memory>
#include <optional>

class NvApiTemps;

// A single worker owns both driver sessions. All opens, queries and shutdowns
// run off the GUI thread; the page only consumes immutable snapshots.
struct NvidiaStatusSample {
    bool available = false, tempsAvailable = false, blackwell = false, pmQueried = false, tempsQueried = false;
    QString uuid;
    unsigned clock = 0;
    std::optional<unsigned> temp, power, limit, memClock, state;
    std::optional<Nvml::Usage> usage;
    std::optional<unsigned long long> reasons;
    std::optional<Nvml::PowerMizer> pm;
    std::optional<int> hotspot, vram;
};
Q_DECLARE_METATYPE(NvidiaStatusSample)

class NvidiaStatusWorker final : public QObject {
    Q_OBJECT
public:
    NvidiaStatusWorker();
    ~NvidiaStatusWorker() override;
    void invalidate(quint64 generation) { wantedGeneration_.store(generation); }
    void sample(quint64 generation, bool readPm, bool readTemps);
    void voltageClock(quint64 generation, quint64 token);
    void close();
Q_SIGNALS:
    void sampled(quint64 generation, NvidiaStatusSample sample);
    void closed();
    void voltageClockReady(quint64 generation, quint64 token, unsigned clock);
private:
    std::atomic<quint64> wantedGeneration_{0};
    std::unique_ptr<Nvml> nvml_;
    std::unique_ptr<NvApiTemps> temps_;
    bool attempted_ = false, tempsTried_ = false, blackwell_ = false;
};
