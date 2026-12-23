#pragma once
// Live readings for Testing (Power Limit Drift). Call from a worker thread, one call at a time.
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
