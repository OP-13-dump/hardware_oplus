/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "AlsSampler.h"

#include <aidl/vendor/lineage/oplus_als/IAreaCapture.h>
#include <android-base/logging.h>

#include <algorithm>
#include <cmath>

#include <time.h>

namespace android {
namespace hardware {
namespace sensors {
namespace V2_1 {
namespace subhal {
namespace implementation {
namespace fusionlight {

using aidl::vendor::lineage::oplus_als::AreaRgbCaptureResult;
using aidl::vendor::lineage::oplus_als::IAreaCapture;
using namespace std::chrono_literals;

namespace {

constexpr auto kServiceRetryPeriod = 2s;
constexpr auto kStopTimeout = 300ms;

std::chrono::nanoseconds GetBootTime() {
    timespec time;
    if (clock_gettime(CLOCK_BOOTTIME, &time) != 0) {
        return 0ns;
    }
    return std::chrono::seconds(time.tv_sec) + std::chrono::nanoseconds(time.tv_nsec);
}

int32_t ToChannel(float value) {
    return std::isfinite(value) ? std::clamp(static_cast<int32_t>(std::lround(value)), 0, 255) : 0;
}

}  // namespace

struct AlsSampler::SharedState {
    explicit SharedState(SampleCallback callback) : sample_callback(std::move(callback)) {}

    std::mutex mutex;
    std::condition_variable condition;
    const SampleCallback sample_callback;
    bool active = false;
    bool immediate = false;
    // Each sampling thread runs for one generation; a thread left behind on a stuck capture
    // call exits without reporting once it returns.
    uint64_t generation = 0;
    uint64_t exited_generation = 0;
};

AlsSampler::AlsSampler(SampleCallback sample_callback)
    : state_(std::make_shared<SharedState>(std::move(sample_callback))) {}

AlsSampler::~AlsSampler() {
    stop();
}

void AlsSampler::setConfig(CwbConfig config) {
    config_ = std::move(config);
}

void AlsSampler::start() {
    {
        std::lock_guard lock(state_->mutex);
        if (state_->active) {
            return;
        }
        state_->active = true;
        state_->immediate = true;
        ++state_->generation;
    }
    thread_ = std::thread(&AlsSampler::threadLoop, this, state_->generation);
}

void AlsSampler::stop() {
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active) {
            return;
        }
        state_->active = false;
        state_->immediate = false;
    }
    state_->condition.notify_all();
    if (!thread_.joinable()) {
        return;
    }
    // stop() runs on the sensor HAL event thread: a capture service that hangs must not stall
    // every sensor, so wait briefly and leave the thread behind if it is still in a call.
    bool exited;
    {
        std::unique_lock lock(state_->mutex);
        const uint64_t generation = state_->generation;
        exited = state_->condition.wait_for(lock, kStopTimeout, [&] {
            return state_->exited_generation >= generation;
        });
    }
    if (exited) {
        thread_.join();
    } else {
        LOG(WARNING) << "IAreaCapture call did not return; leaving the sampling thread behind";
        thread_.detach();
    }
}

void AlsSampler::requestSample() {
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active) {
            return;
        }
        state_->immediate = true;
    }
    state_->condition.notify_all();
}

void AlsSampler::threadLoop(uint64_t generation) {
    // Copies, so a thread left behind by stop() does not depend on this sampler.
    const auto state = state_;
    const auto period = config_.screenshot_period;
    const auto current = [&] { return state->active && state->generation == generation; };
    const auto mark_exited = [&] {
        state->exited_generation = std::max(state->exited_generation, generation);
        state->condition.notify_all();
    };
    auto next_sample = std::chrono::steady_clock::now();
    auto service = GetService<IAreaCapture>();

    for (;;) {
        {
            std::unique_lock lock(state->mutex);
            state->condition.wait_until(lock, next_sample,
                                        [&] { return !current() || state->immediate; });
            if (!current()) {
                mark_exited();
                return;
            }
            state->immediate = false;
        }

        if (service == nullptr || !AIBinder_isAlive(service->asBinder().get())) {
            service = GetService<IAreaCapture>();
        }

        std::optional<CwbSample> sample;
        if (service == nullptr) {
            LOG(WARNING) << "IAreaCapture is unavailable";
            next_sample = std::chrono::steady_clock::now() + kServiceRetryPeriod;
        } else {
            const auto frame_start = GetBootTime();
            AreaRgbCaptureResult result = {};
            const auto status = service->getAreaBrightness(&result);
            if (status.isOk()) {
                sample = CwbSample{ToChannel(result.r), ToChannel(result.g), ToChannel(result.b),
                                   frame_start, GetBootTime()};
                next_sample += period;
                if (next_sample < std::chrono::steady_clock::now()) {
                    next_sample = std::chrono::steady_clock::now();
                }
            } else {
                LOG(WARNING) << "IAreaCapture::getAreaBrightness failed: "
                             << status.getDescription();
                next_sample = std::chrono::steady_clock::now() + kServiceRetryPeriod;
            }
        }

        {
            std::lock_guard lock(state->mutex);
            if (!current()) {
                mark_exited();
                return;
            }
        }
        if (state->sample_callback) {
            state->sample_callback(std::move(sample));
        }
    }
}

}  // namespace fusionlight
}  // namespace implementation
}  // namespace subhal
}  // namespace V2_1
}  // namespace sensors
}  // namespace hardware
}  // namespace android
