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
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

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

// Applying a level blinks the torch, so wait until the level stops changing,
// e.g. while a slider is being dragged.
static constexpr auto kSettleTime = std::chrono::milliseconds(150);

static std::mutex sLock;
static std::condition_variable sCond;
// Level waiting to be applied, 0 if none
static int32_t sPendingLevel = 0;
static std::chrono::steady_clock::time_point sPendingTime;

static int32_t readInt(const char* path) {
    std::string value;
    int32_t result;

    if (!ReadFileToString(path, &value) || !ParseInt(Trim(value), &result)) {
        return 0;
    }

    return result;
}

static int32_t readTorchCurrent() {
    return readInt(kTorchPath);
}

static void applyTorchStrengthLevel(int32_t level) {
    int32_t current = level * kStepMa;

    // Already turned off by the HAL, or already lit at this current, e.g.
    // right after the HAL turned it on.
    if (readInt(kSwitchPath) == 0 || readTorchCurrent() == current) return;

    // The driver only programs the current when the switch is turned on,
    // so turn it off first since the HAL has already lit the torch. Writing 0
    // also detaches the switch from its trigger, so attach it again or the
    // HAL can no longer turn the torch off.
    if (!WriteStringToFile("0", kSwitchPath) ||
        !WriteStringToFile(std::to_string(current), kTorchPath) ||
        !WriteStringToFile("1", kSwitchPath) ||
        !WriteStringToFile(kSwitchTrigger, kSwitchTriggerPath)) {
        PLOG(ERROR) << "Failed to set torch strength to " << level;
    }
}

static void torchWorker() {
    std::unique_lock<std::mutex> lock(sLock);

    while (true) {
        sCond.wait(lock, [] { return sPendingLevel != 0; });

        // Restart the wait whenever the level changes or is dropped.
        if (sCond.wait_until(lock, sPendingTime + kSettleTime) != std::cv_status::timeout ||
            sPendingLevel == 0 ||
            std::chrono::steady_clock::now() < sPendingTime + kSettleTime) {
            continue;
        }

        int32_t level = sPendingLevel;
        sPendingLevel = 0;
        // Keep holding the lock so that turning the torch off waits for this.
        applyTorchStrengthLevel(level);
    }
}

int32_t getTorchStrengthLevelExt() {
    {
        std::lock_guard<std::mutex> lock(sLock);
        if (sPendingLevel != 0) return sPendingLevel;
    }

    int32_t current = readTorchCurrent();
    if (current <= 0) return kDefaultLevel;

    return std::clamp((current + kStepMa / 2) / kStepMa, 1, kMaxLevel);
}

void setTorchStrengthLevelExt(int32_t torchStrength, bool enabled) {
    static std::once_flag sWorkerStarted;
    std::call_once(sWorkerStarted, [] { std::thread(torchWorker).detach(); });

    std::lock_guard<std::mutex> lock(sLock);
    // The HAL turns the torch off by itself, just make sure that a pending
    // level does not turn it back on.
    sPendingLevel = enabled ? torchStrength : 0;
    sPendingTime = std::chrono::steady_clock::now();
    sCond.notify_all();
}
