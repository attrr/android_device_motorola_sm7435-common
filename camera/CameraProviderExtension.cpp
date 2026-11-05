/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "CameraProviderExtension"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include "common/CameraProviderExtension.h"

using android::base::ParseInt;
using android::base::ReadFileToString;
using android::base::Trim;
using android::base::WriteStringToFile;

// The torch current is set in mA, the switch applies it to the LED.
static constexpr const char* kTorchPath = "/sys/class/leds/led:torch_0/brightness";
static constexpr const char* kSwitchPath = "/sys/class/leds/led:switch_2/brightness";
static constexpr const char* kSwitchTriggerPath = "/sys/class/leds/led:switch_2/trigger";
// The trigger the camera HAL uses to turn the torch on and off
static constexpr const char* kSwitchTrigger = "switch2_trigger";

static constexpr int32_t kStepMa = 50;
// qcom,max-current of the torch node
static constexpr int32_t kMaxLevel = 10;
// qcom,current-ma of the torch node
static constexpr int32_t kDefaultLevel = 6;

bool supportsTorchStrengthControlExt() {
    static const bool supported = [] {
        if (access(kTorchPath, W_OK) != 0 || access(kSwitchPath, W_OK) != 0 ||
            access(kSwitchTriggerPath, W_OK) != 0) {
            PLOG(WARNING) << "Torch strength control is unavailable";
            return false;
        }
        return true;
    }();

    return supported;
}

int32_t getTorchDefaultStrengthLevelExt() {
    return kDefaultLevel;
}

int32_t getTorchMaxStrengthLevelExt() {
    return kMaxLevel;
}

int32_t getTorchStrengthLevelExt() {
    std::string value;
    int32_t current;

    if (!ReadFileToString(kTorchPath, &value) || !ParseInt(Trim(value), &current) ||
        current <= 0) {
        return kDefaultLevel;
    }

    return std::clamp((current + kStepMa / 2) / kStepMa, 1, kMaxLevel);
}

void setTorchStrengthLevelExt(int32_t torchStrength, bool enabled) {
    // The HAL turns the torch off by itself.
    if (!enabled) return;

    // The driver only programs the current when the switch is turned on,
    // so turn it off first if the HAL has already lit the torch. Writing 0
    // also detaches the switch from its trigger, so attach it again or the
    // HAL can no longer turn the torch off.
    if (!WriteStringToFile("0", kSwitchPath) ||
        !WriteStringToFile(std::to_string(torchStrength * kStepMa), kTorchPath) ||
        !WriteStringToFile("1", kSwitchPath) ||
        !WriteStringToFile(kSwitchTrigger, kSwitchTriggerPath)) {
        PLOG(ERROR) << "Failed to set torch strength to " << torchStrength;
    }
}
