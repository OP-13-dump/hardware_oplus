/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FusionLightPlugin.h"

#include <algorithm>
#include <cstdint>
#include <utility>

#include <android-base/logging.h>
#include <hardware/sensors.h>

using ::android::hardware::sensors::V1_0::MetaDataEventType;
using ::android::hardware::sensors::V1_0::SensorFlagBits;

namespace android {
namespace hardware {
namespace sensors {
namespace V2_1 {
namespace subhal {
namespace implementation {
namespace fusionlight {
namespace {

constexpr auto kTypeUnderScreenRgbSensor = static_cast<SensorType>(33171070);
constexpr auto kTypeMainFusionConfigSensor = static_cast<SensorType>(33171042);
constexpr auto kTypeRearLightSensor = static_cast<SensorType>(33171055);

#ifdef STOCK_BRIGHTNESS_LUX
constexpr bool kStockBrightnessLux = true;
#else
constexpr bool kStockBrightnessLux = false;
#endif
constexpr auto kStockLuxStringType = "org.penguin.sensor.auto_brightness_lux";
constexpr auto kTypeStockLux = static_cast<SensorType>(
        static_cast<int32_t>(SensorType::DEVICE_PRIVATE_BASE) + 0x4c58);
constexpr int64_t kInternalSamplingPeriodNs = 200000000;

}  // anonymous namespace

FusionLightPlugin::FusionLightPlugin()
    : fusion_light_([this](Event event) { emitFusionEvent(std::move(event)); }) {
    if (kStockBrightnessLux) {
        stock_lux_ = std::make_unique<StockLuxSensor>(
                [this](int64_t timestamp_ns, float lux) { emitStockLux(timestamp_ns, lux); });
    }
}

bool FusionLightPlugin::probe(const std::vector<SensorInfo>& sensors, PluginHost& host) {
    const auto high_pwm = std::ranges::find(sensors, kTypeUnderScreenRgbSensor, &SensorInfo::type);
    if (high_pwm == sensors.end()) {
        return false;
    }

    const auto main_profile_sensor =
            std::ranges::find(sensors, kTypeMainFusionConfigSensor, &SensorInfo::type);
    const auto profile_sensor =
            main_profile_sensor == sensors.end() ? high_pwm : main_profile_sensor;

    SensorInfo info = *high_pwm;
    info.name = "Oplus FusionLight Sensor";
    info.type = SensorType::LIGHT;
    info.typeAsString = "";
    info.flags &= ~(static_cast<uint32_t>(SensorFlagBits::MASK_DIRECT_REPORT) |
                    static_cast<uint32_t>(SensorFlagBits::MASK_DIRECT_CHANNEL));

    host_ = &host;
    high_pwm_handle_ = high_pwm->sensorHandle;
    fusion_light_handle_ = host.addSensor(std::move(info));
    fusion_light_.initialize(profile_sensor->name.c_str());
    if (kStockBrightnessLux) {
        addStockLux(sensors, *high_pwm, host);
    }
    LOG(INFO) << "Added FusionLight sensor " << fusion_light_handle_
              << " backed by high-PWM RGB sensor " << high_pwm_handle_;
    return true;
}

void FusionLightPlugin::addStockLux(const std::vector<SensorInfo>& sensors, const SensorInfo& light,
                                    PluginHost& host) {
    SensorInfo info = light;
    info.name = "Penguin Auto Brightness Lux";
    info.type = kTypeStockLux;
    info.typeAsString = kStockLuxStringType;
    info.flags = static_cast<uint32_t>(SensorFlagBits::ON_CHANGE_MODE);
    info.fifoReservedEventCount = 0;
    info.fifoMaxEventCount = 0;
    info.requiredPermission = "";
    stock_lux_handle_ = host.addSensor(std::move(info));

    const SensorInfo* proximity = nullptr;
    for (const auto& sensor : sensors) {
        if (sensor.type == SensorType::PROXIMITY &&
            (proximity == nullptr || ((proximity->flags & SensorFlagBits::WAKE_UP) &&
                                      !(sensor.flags & SensorFlagBits::WAKE_UP)))) {
            proximity = &sensor;
        }
        if (sensor.type == kTypeRearLightSensor && rear_light_.handle < 0) {
            rear_light_.handle = sensor.sensorHandle;
        }
    }
    proximity_.handle = proximity != nullptr ? proximity->sensorHandle : -1;
    LOG(INFO) << "Added stock lux sensor " << stock_lux_handle_ << ", proximity "
              << proximity_.handle << ", rear light " << rear_light_.handle;
}

FusionLightPlugin::SharedSensor* FusionLightPlugin::sharedSensor(int32_t sensor_handle) {
    if (stock_lux_handle_ < 0 || sensor_handle < 0) {
        return nullptr;
    }
    if (sensor_handle == proximity_.handle) {
        return &proximity_;
    }
    if (sensor_handle == rear_light_.handle) {
        return &rear_light_;
    }
    return nullptr;
}

void FusionLightPlugin::setInternalLocked(SharedSensor& sensor, bool enabled) {
    if (sensor.handle < 0 || sensor.internal == enabled) {
        return;
    }
    if (!sensor.framework.load()) {
        if (enabled) {
            next().batch(sensor.handle, kInternalSamplingPeriodNs, 0);
        }
        const auto result = next().activate(sensor.handle, enabled);
        if (result != Result::OK) {
            LOG(WARNING) << "StockLux: activate(" << sensor.handle << ", " << enabled
                         << ") failed: " << toString(result);
            if (enabled) {
                return;
            }
        }
    }
    sensor.internal = enabled;
}

void FusionLightPlugin::reset() {
    {
        std::lock_guard lock(control_mutex_);
        raw_enabled_ = false;
        fusion_light_enabled_.store(false);
        stock_lux_enabled_.store(false);
        for (SharedSensor* shared : {&proximity_, &rear_light_}) {
            shared->framework.store(false);
            shared->internal = false;
        }
        if (stock_lux_ != nullptr) {
            stock_lux_->setEnabled(false);
        }
        fusion_light_.setEnabled(false);
    }
    {
        std::lock_guard lock(flush_mutex_);
        pending_flushes_.clear();
    }
}

Result FusionLightPlugin::activate(int32_t sensor_handle, bool enabled) {
    if (sensor_handle == fusion_light_handle_) {
        return setEnabled(Requester::kFusionLight, enabled);
    }
    if (sensor_handle == high_pwm_handle_) {
        return setEnabled(Requester::kRaw, enabled);
    }
    if (stock_lux_handle_ >= 0 && sensor_handle == stock_lux_handle_) {
        return setEnabled(Requester::kStockLux, enabled);
    }

    std::lock_guard lock(control_mutex_);
    SharedSensor* shared = sharedSensor(sensor_handle);
    if (shared == nullptr) {
        return next().activate(sensor_handle, enabled);
    }
    if (shared->framework.load() == enabled) {
        return Result::OK;
    }
    if (!shared->internal) {
        auto result = next().activate(sensor_handle, enabled);
        if (result != Result::OK) {
            return result;
        }
    }
    shared->framework.store(enabled);
    return Result::OK;
}

Result FusionLightPlugin::batch(int32_t sensor_handle, int64_t sampling_period_ns,
                                int64_t max_report_latency_ns) {
    BatchRequest* request = nullptr;
    if (sensor_handle == fusion_light_handle_) {
        request = &fusion_light_batch_;
    } else if (stock_lux_handle_ >= 0 && sensor_handle == stock_lux_handle_) {
        request = &stock_lux_batch_;
    } else if (sensor_handle >= 0 && sensor_handle == high_pwm_handle_) {
        request = &raw_batch_;
    }
    if (request == nullptr) {
        return next().batch(sensor_handle, sampling_period_ns, max_report_latency_ns);
    }

    std::lock_guard lock(control_mutex_);
    *request = BatchRequest{sampling_period_ns, max_report_latency_ns};
    return applyLightBatchLocked();
}

Result FusionLightPlugin::applyLightBatchLocked() {
    // Merge the requests like the framework does, or a batching client slows auto-brightness down.
    const std::pair<const BatchRequest*, bool> requests[] = {
            {&raw_batch_, raw_enabled_},
            {&fusion_light_batch_, fusion_light_enabled_.load()},
            {&stock_lux_batch_, stock_lux_enabled_.load()},
    };
    int64_t period_ns = INT64_MAX;
    int64_t latency_ns = INT64_MAX;
    // Prefer the enabled clients; before any is enabled, use every request so far.
    for (const bool enabled_only : {true, false}) {
        for (const auto& [request, enabled] : requests) {
            if (request->period_ns < 0 || (enabled_only && !enabled)) {
                continue;
            }
            period_ns = std::min(period_ns, request->period_ns);
            latency_ns = std::min(latency_ns, request->latency_ns);
        }
        if (period_ns != INT64_MAX) {
            break;
        }
    }
    if (period_ns == INT64_MAX) {
        return Result::OK;
    }
    return next().batch(high_pwm_handle_, period_ns, latency_ns);
}

Result FusionLightPlugin::flush(int32_t sensor_handle) {
    if (sensor_handle == fusion_light_handle_) {
        return requestFlush(Requester::kFusionLight);
    }
    if (sensor_handle == high_pwm_handle_) {
        return requestFlush(Requester::kRaw);
    }
    if (stock_lux_handle_ >= 0 && sensor_handle == stock_lux_handle_) {
        if (!stock_lux_enabled_.load()) {
            return Result::BAD_VALUE;
        }
        Event event{};
        event.sensorHandle = sensor_handle;
        event.sensorType = SensorType::META_DATA;
        event.u.meta.what = MetaDataEventType::META_DATA_FLUSH_COMPLETE;
        host_->emitEvents({event});
        return Result::OK;
    }
    return next().flush(sensor_handle);
}

Result FusionLightPlugin::setEnabled(Requester requester, bool enabled) {
    std::lock_guard lock(control_mutex_);

    const bool stock_lux_request = requester == Requester::kStockLux;
    bool raw = raw_enabled_;
    bool fusion_light = fusion_light_enabled_.load();
    bool stock_lux = stock_lux_enabled_.load();
    bool& requested = requester == Requester::kFusionLight ? fusion_light
                      : stock_lux_request                  ? stock_lux
                                                           : raw;
    if (requested == enabled) {
        return Result::OK;
    }

    const bool was_physically_enabled = raw || fusion_light || stock_lux;
    const bool was_processing = fusion_light || stock_lux;
    requested = enabled;
    const bool should_be_physically_enabled = raw || fusion_light || stock_lux;
    const bool should_process = fusion_light || stock_lux;

    if (stock_lux_request && enabled) {
        setInternalLocked(proximity_, true);
        setInternalLocked(rear_light_, true);
    }
    if (was_physically_enabled != should_be_physically_enabled) {
        auto result = next().activate(high_pwm_handle_, should_be_physically_enabled);
        if (result != Result::OK) {
            if (stock_lux_request && enabled) {
                setInternalLocked(proximity_, false);
                setInternalLocked(rear_light_, false);
            }
            return result;
        }
    }

    raw_enabled_ = raw;
    fusion_light_enabled_.store(fusion_light);
    stock_lux_enabled_.store(stock_lux);
    if (should_be_physically_enabled) {
        applyLightBatchLocked();
    }
    if (was_processing != should_process) {
        fusion_light_.setEnabled(should_process);
    }
    if (stock_lux_request) {
        stock_lux_->setEnabled(enabled);
        if (!enabled) {
            setInternalLocked(proximity_, false);
            setInternalLocked(rear_light_, false);
        }
    }
    return Result::OK;
}

Result FusionLightPlugin::requestFlush(Requester requester) {
    std::lock_guard flush_call_lock(flush_call_mutex_);
    {
        std::lock_guard lock(control_mutex_);
        const bool enabled =
                requester == Requester::kFusionLight ? fusion_light_enabled_.load() : raw_enabled_;
        if (!enabled) {
            return Result::BAD_VALUE;
        }
    }

    {
        std::lock_guard lock(flush_mutex_);
        pending_flushes_.push_back(requester);
    }

    auto result = next().flush(high_pwm_handle_);
    if (result != Result::OK) {
        std::lock_guard lock(flush_mutex_);
        if (!pending_flushes_.empty()) {
            pending_flushes_.pop_back();
        }
    }
    return result;
}

void FusionLightPlugin::onEvents(std::vector<Event>& events) {
    std::vector<Event> output;
    output.reserve(events.size());

    for (auto& event : events) {
        if (event.sensorType == SensorType::META_DATA &&
            event.u.meta.what == MetaDataEventType::META_DATA_FLUSH_COMPLETE &&
            event.sensorHandle == high_pwm_handle_) {
            Requester requester = Requester::kRaw;
            {
                std::lock_guard lock(flush_mutex_);
                if (!pending_flushes_.empty()) {
                    requester = pending_flushes_.front();
                    pending_flushes_.pop_front();
                }
            }
            if (requester == Requester::kFusionLight) {
                event.sensorHandle = fusion_light_handle_;
                fusion_light_.completeFlush(std::move(event));
                continue;
            }
            output.push_back(std::move(event));
            continue;
        }

        if (stock_lux_handle_ >= 0 && event.sensorType != SensorType::META_DATA) {
            SharedSensor* shared = sharedSensor(event.sensorHandle);
            if (shared != nullptr) {
                if (stock_lux_enabled_.load()) {
                    if (shared == &proximity_) {
                        stock_lux_->onProximity(event.u.scalar);
                    } else {
                        stock_lux_->onAuxLux(event.u.scalar);
                    }
                }
                if (!shared->framework.load()) {
                    continue;
                }
            }
        }

        // Forward every non-flush event unchanged.
        if (event.sensorType == kTypeUnderScreenRgbSensor &&
            (fusion_light_enabled_.load() || stock_lux_enabled_.load())) {
            fusion_light_.process(event, fusion_light_handle_);
        }
        output.push_back(std::move(event));
    }

    events = std::move(output);
}

void FusionLightPlugin::emitStockLux(int64_t timestamp_ns, float lux) {
    if (!stock_lux_enabled_.load() || host_ == nullptr) {
        return;
    }
    Event event{};
    event.timestamp = timestamp_ns;
    event.sensorHandle = stock_lux_handle_;
    event.sensorType = kTypeStockLux;
    event.u.scalar = lux;
    host_->emitEvents({event});
}

void FusionLightPlugin::emitFusionEvent(Event event) {
    if (event.sensorType != SensorType::META_DATA && stock_lux_enabled_.load()) {
        stock_lux_->onMainLux(event.u.scalar);
    }
    if (!fusion_light_enabled_.load() || host_ == nullptr) {
        return;
    }
    std::vector<Event> events;
    events.push_back(std::move(event));
    host_->emitEvents(std::move(events));
}

}  // namespace fusionlight

namespace oplus {

std::unique_ptr<Plugin> CreateFusionLightPlugin() {
    return std::make_unique<fusionlight::FusionLightPlugin>();
}

}  // namespace oplus
}  // namespace implementation
}  // namespace subhal
}  // namespace V2_1
}  // namespace sensors
}  // namespace hardware
}  // namespace android
