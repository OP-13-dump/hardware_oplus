/*
 * SPDX-FileCopyrightText: 2025 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <unistd.h>

#include <memory>
#include <thread>

#include <aidl/vendor/oplus/hardware/radio/IOplusRadio.h>

#include "OplusRadioResponse.h"

using aidl::vendor::oplus::hardware::radio::IOplusRadio;
using aidl::vendor::oplus::hardware::radio::NrModeResponseState;
using aidl::vendor::oplus::hardware::radio::OplusRadioResponse;
using android::base::GetIntProperty;
using std::chrono_literals::operator""s;

namespace {

enum OplusNrMode {
    NSA_PRE,
    NSA_ONLY,
    SA_ONLY,
    SA_PRE,
    NR_MODE_MAX,
};
constexpr auto kDefaultAutoNrMode = SA_PRE;
constexpr auto kPropertyDefaultAutoNrMode = "ro.vendor.radio.auto_nr_mode";

constexpr auto kIRadioAidlServiceName = "vendor.oplus.hardware.radio.IRadioStable/OplusRadio";
constexpr auto kMaxSimSlot = 2;
constexpr auto kOplusRilSerial = 1001;

OplusNrMode GetDefaultAutoNrMode() {
    auto mode = GetIntProperty(kPropertyDefaultAutoNrMode, static_cast<int>(kDefaultAutoNrMode));
    if (mode < NSA_PRE || mode >= NR_MODE_MAX) {
        LOG(WARNING) << "Invalid NR mode: " << mode << ", using default: " << kDefaultAutoNrMode;
        return kDefaultAutoNrMode;
    }
    return static_cast<OplusNrMode>(mode);
}

};  // anonymous namespace

int main() {
    int rc = EXIT_SUCCESS;

    ABinderProcess_setThreadPoolMaxThreadCount(1);
    ABinderProcess_startThreadPool();

    auto mode = GetDefaultAutoNrMode();
    for (auto i = 0; i < kMaxSimSlot; ++i) {
        auto instance = kIRadioAidlServiceName + std::to_string(i);
        if (!AServiceManager_isDeclared(instance.c_str())) {
            // Instance not declared in manifest, skip.
            continue;
        }
        auto radio = IOplusRadio::fromBinder(
                ndk::SpAIBinder(AServiceManager_waitForService(instance.c_str())));
        if (!radio) {
            LOG(DEBUG) << "Failed to get service " << instance;
            continue;
        }

        auto state = std::make_shared<NrModeResponseState>();
        auto resp_cb = ndk::SharedRefBase::make<OplusRadioResponse>(state);
        radio->setCallback(resp_cb, nullptr);

        bool succeed = false;
        for (auto retry = 100; retry > 0; --retry) {
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->result.reset();
            }
            auto status = radio->setNrMode(kOplusRilSerial, mode);
            std::optional<int32_t> result;
            if (status.isOk()) {
                std::unique_lock<std::mutex> lock(state->mutex);
                state->cv.wait_for(lock, 5s, [&] { return state->result.has_value(); });
                result = state->result;
            }
            if (!status.isOk() || !result.has_value() || *result != 0) {
                LOG(ERROR) << "setNrMode failed for SIM" << i
                           << ", (remaining retries: " << retry - 1 << ")";
                std::this_thread::sleep_for(1s);
                continue;
            }
            succeed = true;
            break;
        }
        radio->setCallback(nullptr, nullptr);
        if (!succeed) rc = EXIT_FAILURE;
    }

    _exit(rc);
}
