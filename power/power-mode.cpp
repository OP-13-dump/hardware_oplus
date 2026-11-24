/*
 * SPDX-FileCopyrightText: 2024-2025 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <aidl/android/hardware/power/BnPower.h>
#include <aidl/vendor/oplus/hardware/charger/ICharger.h>
#include <aidl/vendor/oplus/hardware/subsys_interface/subsys_radio/ISubsysRadio.h>
#include <aidl/vendor/oplus/hardware/touch/IOplusTouch.h>

#include <android-base/logging.h>
#include <android/binder_manager.h>

#include <OplusTouchConstants.h>

#include <atomic>

#include "charger-cool-down.h"

using aidl::android::hardware::power::Mode;
using aidl::vendor::oplus::hardware::charger::ICharger;
using aidl::vendor::oplus::hardware::subsys_interface::subsys_radio::ISubsysRadio;
using aidl::vendor::oplus::hardware::touch::IOplusTouch;

#ifdef LIBPERFMGR_EXT
namespace aidl::google::hardware::power::impl::pixel {
#else
namespace aidl::android::hardware::power::impl {
#endif

namespace {

/*
 * subsys_daemon keeps its QMI OTT link-latency, DSD and NAS indications
 * enabled until it is told the screen is off. On stock the OPlus telephony
 * framework does that; without it the modem reports link latency at ~1 Hz
 * forever and keeps waking the AP. sendScreenState is oneway, so this never
 * blocks the power HAL.
 */
void notifySubsysScreenState(bool interactive) {
    static std::atomic<int32_t> serial{0};

    for (const char* slot : {"slot1", "slot2"}) {
        const std::string instance = std::string() + ISubsysRadio::descriptor + "/" + slot;
        std::shared_ptr<ISubsysRadio> radio = ISubsysRadio::fromBinder(
                ndk::SpAIBinder(AServiceManager_checkService(instance.c_str())));
        if (!radio) {
            continue;
        }

        auto status = radio->sendScreenState(++serial, interactive ? 1 : 0);
        if (!status.isOk()) {
            LOG(WARNING) << "ISubsysRadio/" << slot
                         << " sendScreenState failed: " << status.getDescription();
        }
    }
}

}  // namespace

bool isDeviceSpecificModeSupported(Mode type, bool* _aidl_return) {
    switch (type) {
#ifndef TAP_TO_WAKE_NODE
        case Mode::DOUBLE_TAP_TO_WAKE:
            *_aidl_return = true;
            return true;
#endif
        default:
            return false;
    }
}

bool setDeviceSpecificMode(Mode type, bool enabled) {
    switch (type) {
#ifndef TAP_TO_WAKE_NODE
        case Mode::DOUBLE_TAP_TO_WAKE: {
            std::string tmp;
            int contents = 0;

            const std::string instance = std::string() + IOplusTouch::descriptor + "/default";
            std::shared_ptr<IOplusTouch> oplusTouch = IOplusTouch::fromBinder(
                    ndk::SpAIBinder(AServiceManager_waitForService(instance.c_str())));
            LOG(INFO) << "Power mode: " << toString(type) << " isDoubleTapEnabled: " << enabled;

            oplusTouch->touchReadNodeFile(OplusTouchConstants::DEFAULT_TP_IC_ID,
                                          OplusTouchConstants::DOUBLE_TAP_INDEP_NODE, &tmp);
            contents = std::stoi(tmp, nullptr, 16);

            if (enabled) {
                contents |= OplusTouchConstants::DOUBLE_TAP_GESTURE;
            } else {
                contents &= ~OplusTouchConstants::DOUBLE_TAP_GESTURE;
            }

            int aidl_return = 0;
            oplusTouch->touchWriteNodeFile(OplusTouchConstants::DEFAULT_TP_IC_ID,
                                           OplusTouchConstants::DOUBLE_TAP_ENABLE_NODE, "1",
                                           &aidl_return);
            oplusTouch->touchWriteNodeFile(OplusTouchConstants::DEFAULT_TP_IC_ID,
                                           OplusTouchConstants::DOUBLE_TAP_INDEP_NODE,
                                           std::to_string(contents), &aidl_return);
            return true;
        }
#endif
        case Mode::INTERACTIVE: {
            const std::string instance = std::string() + ICharger::descriptor + "/default";
            std::shared_ptr<ICharger> charger = ICharger::fromBinder(
                    ndk::SpAIBinder(AServiceManager_checkService(instance.c_str())));
            if (charger) {
                int aidl_return = 0;
                charger->notifyScreenStatus(enabled, &aidl_return);
            }
            oplus::power::setChargerCoolDownActive(enabled);
            notifySubsysScreenState(enabled);
            return false;
        }
        default:
            return false;
    }
}

}  // namespace
