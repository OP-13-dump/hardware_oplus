/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>

#include <SensorsPlugin.h>

#include "FusionLightProcessor.h"
#include "StockLuxSensor.h"

namespace android {
namespace hardware {
namespace sensors {
namespace V2_1 {
namespace subhal {
namespace implementation {
namespace fusionlight {

using oplus::PluginHost;
using oplus::Result;
using oplus::SensorInfo;

// Adds a light sensor computed from the under-screen high-PWM RGB sensor, sharing it with
// direct clients of the RGB sensor.
class FusionLightPlugin : public oplus::Plugin {
  public:
    FusionLightPlugin();

    const char* getName() const override { return "FusionLight"; }
    bool probe(const std::vector<SensorInfo>& sensors, PluginHost& host) override;
    void reset() override;
    void onEvents(std::vector<Event>& events) override;

    Result activate(int32_t sensor_handle, bool enabled) override;
    Result batch(int32_t sensor_handle, int64_t sampling_period_ns,
                 int64_t max_report_latency_ns) override;
    Result flush(int32_t sensor_handle) override;

  private:
    enum class Requester {
        kRaw,
        kFusionLight,
        kStockLux,
    };

    // A batch() request for the physical light sensor.
    struct BatchRequest {
        int64_t period_ns = -1;
        int64_t latency_ns = 0;
    };

    // A backend sensor the stock lux sensor listens to, shared with framework clients.
    struct SharedSensor {
        int32_t handle = -1;
        std::atomic_bool framework = false;
        bool internal = false;
    };

    Result setEnabled(Requester requester, bool enabled);
    Result requestFlush(Requester requester);
    void emitFusionEvent(Event event);
    void emitStockLux(int64_t timestamp_ns, float lux);
    void addStockLux(const std::vector<SensorInfo>& sensors, const SensorInfo& light,
                     PluginHost& host);
    SharedSensor* sharedSensor(int32_t sensor_handle);
    void setInternalLocked(SharedSensor& sensor, bool enabled);
    Result applyLightBatchLocked();

    PluginHost* host_ = nullptr;
    FusionLightProcessor fusion_light_;
    int32_t high_pwm_handle_ = -1;
    int32_t fusion_light_handle_ = -1;

    std::mutex control_mutex_;
    std::mutex flush_call_mutex_;
    std::mutex flush_mutex_;
    std::deque<Requester> pending_flushes_;
    bool raw_enabled_ = false;
    std::atomic_bool fusion_light_enabled_ = false;

    // The raw, FusionLight and auto-brightness lux sensors share one physical sensor, so its
    // rate is the fastest and its latency the lowest of their requests.
    BatchRequest raw_batch_;
    BatchRequest fusion_light_batch_;
    BatchRequest stock_lux_batch_;

    std::unique_ptr<StockLuxSensor> stock_lux_;
    int32_t stock_lux_handle_ = -1;
    std::atomic_bool stock_lux_enabled_ = false;
    SharedSensor proximity_;
    SharedSensor rear_light_;
};

}  // namespace fusionlight
}  // namespace implementation
}  // namespace subhal
}  // namespace V2_1
}  // namespace sensors
}  // namespace hardware
}  // namespace android
