#pragma once
// Live readings for Testing (Power Limit Drift, NVIDIA sleep trials). Call from a worker thread, one call at a time.
#include "lightingsources.h"
#include "testingmodel.h"
#include <memory>

class Nvml;

class LimitSampler {
public:
    LimitSampler();
    ~LimitSampler();
    /// `liveGpu`: also ask the NVIDIA driver, but only while the GPU is already awake. The open driver session
    /// keeps the GPU from suspending, so without it the GPU is left alone.
    healthtesting::LimitSample sample(bool liveGpu);

private:
    void readGpu(healthtesting::LimitSample &sample);
    std::unique_ptr<Nvml> nvml_;
    QString address_;
    lightingsources::CpuTicks ticks_;
};

/// The conditions a sleep trial starts from: driver, kernel, GPU mode, options, and the video memory in use when
/// the GPU is already awake (its driver session is closed again at once). Writes nothing and starts no sleep.
QJsonObject sleepTrialStart();
/// The sleep log, saved GPU events and before / after sleep differences.
healthtesting::SleepEvidence sleepEvidence();
/// One reading for healthtesting::errorPeriods. Reads sysfs and the saved event log only, so it never wakes the GPU.
QJsonObject errorReading(const QJsonObject &nvidiaSnapshot);
