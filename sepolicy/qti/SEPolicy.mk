#
# Copyright (C) 2022-2024 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

SEPOLICY_PLATFORM := $(subst device/qcom/sepolicy_vndr/,,$(SEPOLICY_PATH))

# SEPOLICY_PATH may not be set yet when this file is included, depending on the
# board config include order. Fall back to the QCOM kernel family so legacy
# targets do not pull in the UM-only common rules.
ifeq ($(strip $(SEPOLICY_PLATFORM)),)
ifeq ($(call is-board-platform-in-list, $(4_9_FAMILY) $(4_14_FAMILY) $(4_19_FAMILY) $(5_4_FAMILY)),true)
SEPOLICY_PLATFORM := legacy-um
else ifeq ($(call is-board-platform-in-list, $(5_10_FAMILY)), true)
SEPOLICY_PLATFORM := sm8450
else ifeq ($(call is-board-platform-in-list, $(5_15_FAMILY)), true)
SEPOLICY_PLATFORM := sm8550
else ifeq ($(call is-board-platform-in-list, $(6_1_FAMILY)), true)
SEPOLICY_PLATFORM := sm8650
else ifeq ($(call is-board-platform-in-list, $(6_6_FAMILY)), true)
SEPOLICY_PLATFORM := sm8750
else ifeq ($(call is-board-platform-in-list, $(6_12_FAMILY)), true)
SEPOLICY_PLATFORM := sm8850
endif
endif

BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/vendor \
    hardware/oplus/sepolicy/qti/vendor/$(SEPOLICY_PLATFORM)

ifeq ($(TARGET_BUILD_VARIANT),user)
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/vendor/user
endif

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/private \
    hardware/oplus/sepolicy/qti/private/$(SEPOLICY_PLATFORM)

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/public \
    hardware/oplus/sepolicy/qti/public/$(SEPOLICY_PLATFORM)

ifneq ($(SEPOLICY_PLATFORM), legacy-um)
BOARD_VENDOR_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/vendor/common-um

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/private/common-um

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    hardware/oplus/sepolicy/qti/public/common-um
endif
