/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 *
 * USB HID & BLE HOGP keyboard transport layer.
 * Adopts built-in arduino-esp32 USB / USBHIDKeyboard (Apache-2.0 / LGPL-2.1-or-later,
 * TinyUSB MIT) and BLE / BLEHIDDevice / Apache NimBLE (Apache-2.0).
 */
#pragma once

#include <stdint.h>
#include <string>

namespace hid_kb {

enum class Transport {
    USB,
    BLE,
};

// 标准 8 字节 HID Boot Keyboard 报告：[modifiers, reserved, key1..key6]
struct HidKeyReport {
    uint8_t modifiers = 0;
    uint8_t reserved = 0;
    uint8_t keys[6] = {0, 0, 0, 0, 0, 0};

    bool operator==(const HidKeyReport& rhs) const {
        if (modifiers != rhs.modifiers || reserved != rhs.reserved) return false;
        for (int i = 0; i < 6; ++i) {
            if (keys[i] != rhs.keys[i]) return false;
        }
        return true;
    }

    bool operator!=(const HidKeyReport& rhs) const {
        return !(*this == rhs);
    }
};

struct LedState {
    bool num_lock = false;
    bool caps_lock = false;
    bool scroll_lock = false;
};

constexpr const char* BLE_DEVICE_NAME = "Cardputer-Adv KB";

// USB 有线键盘接口（依赖全局 TinyUSB 复合设备注册，应在 setup() 早期调用）
void initUsb();
bool isUsbConnected();

// BLE 蓝牙键盘接口（基于 arduino-esp32 内置 NimBLE BLEHIDDevice，按需启停）
bool startBle(uint8_t battery_pct = 100);
void stopBle();
bool isBleEnabled();
bool isBleConnected();
bool isBleEncrypted();
std::string blePeerAddress();
void disconnectBle();
int getBleBondCount();
bool clearBleBonds();
void updateBleBattery(uint8_t pct);

// 统一 HID 发送与状态接口
bool isConnected(Transport mode);
bool sendReport(Transport mode, const HidKeyReport& report);
void releaseAll(Transport mode);
LedState getLedState(Transport mode);

}  // namespace hid_kb
