/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 *
 * USB HID & BLE HOGP keyboard backend implementation.
 *
 * Open-source components adopted from the installed arduino-esp32 core:
 * - USB / USBHID (Apache-2.0, Espressif Systems) & TinyUSB (MIT)
 * - USBHIDKeyboard (LGPL-2.1-or-later, Arduino LLC / Peter Barrett)
 * - BLEDevice / BLEServer / BLEHIDDevice / BLESecurity / BLEAdvertising
 *   (Apache-2.0, Espressif Systems, Neil Kolban, chegewara, Ryan Powell &
 *    NimBLE-Arduino contributors), backed by Apache NimBLE (Apache-2.0)
 *
 * Note: Keep this translation unit free of <M5Cardputer.h> and
 * <HIDKeyboardTypes.h> to avoid KEY_* macro collisions.
 */
#include "hid_keyboard.h"

#include <Arduino.h>
#include <BLE2902.h>
#include <BLEAdvertising.h>
#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <BLESecurity.h>
#include <BLEServer.h>
#include <USB.h>
#include <USBCDC.h>
#include <USBHIDKeyboard.h>
#include <host/ble_store.h>

#include <cstring>

namespace {

// 仅在 Device 模式下按需构造并向 TinyUSB 注册复合 CDC+HID 接口，避免 Host 模式启动时占用 USB-OTG
USBCDC* g_usb_cdc = nullptr;
USBHIDKeyboard* g_usb_kbd = nullptr;

volatile bool g_usb_mounted = false;
volatile bool g_usb_suspended = false;
volatile uint8_t g_usb_leds = 0;

void usbEventCallback(void*, esp_event_base_t event_base, int32_t event_id, void*) {
    if (event_base != ARDUINO_USB_EVENTS) return;
    switch (event_id) {
        case ARDUINO_USB_STARTED_EVENT:
            g_usb_mounted = true;
            g_usb_suspended = false;
            break;
        case ARDUINO_USB_STOPPED_EVENT:
            g_usb_mounted = false;
            g_usb_suspended = false;
            break;
        case ARDUINO_USB_SUSPEND_EVENT:
            g_usb_suspended = true;
            break;
        case ARDUINO_USB_RESUME_EVENT:
            g_usb_suspended = false;
            break;
        default:
            break;
    }
}

void usbHidLedCallback(void*, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == ARDUINO_USB_HID_KEYBOARD_EVENTS &&
        event_id == ARDUINO_USB_HID_KEYBOARD_LED_EVENT && event_data) {
        auto* data = static_cast<arduino_usb_hid_keyboard_event_data_t*>(event_data);
        g_usb_leds = data->leds;
    }
}

// 标准 63 字节 Boot-compatible HID 键盘描述符（Report ID = 1，输入 8 字节，输出 1 字节 LED）
const uint8_t kKeyboardReportMap[] = {
    0x05, 0x01,  // Usage Page (Generic Desktop)
    0x09, 0x06,  // Usage (Keyboard)
    0xA1, 0x01,  // Collection (Application)
    0x85, 0x01,  //   Report ID (1)
    0x05, 0x07,  //   Usage Page (Key Codes)
    0x19, 0xE0,  //   Usage Minimum (224 / Left Control)
    0x29, 0xE7,  //   Usage Maximum (231 / Right GUI)
    0x15, 0x00,  //   Logical Minimum (0)
    0x25, 0x01,  //   Logical Maximum (1)
    0x75, 0x01,  //   Report Size (1)
    0x95, 0x08,  //   Report Count (8)
    0x81, 0x02,  //   Input (Data, Variable, Absolute) - Modifier byte
    0x95, 0x01,  //   Report Count (1)
    0x75, 0x08,  //   Report Size (8)
    0x81, 0x01,  //   Input (Constant) - Reserved byte
    0x95, 0x05,  //   Report Count (5)
    0x75, 0x01,  //   Report Size (1)
    0x05, 0x08,  //   Usage Page (LEDs)
    0x19, 0x01,  //   Usage Minimum (Num Lock)
    0x29, 0x05,  //   Usage Maximum (Kana)
    0x91, 0x02,  //   Output (Data, Variable, Absolute) - LED state
    0x95, 0x01,  //   Report Count (1)
    0x75, 0x03,  //   Report Size (3)
    0x91, 0x01,  //   Output (Constant) - LED padding
    0x95, 0x06,  //   Report Count (6)
    0x75, 0x08,  //   Report Size (8)
    0x15, 0x00,  //   Logical Minimum (0)
    0x25, 0x65,  //   Logical Maximum (101)
    0x05, 0x07,  //   Usage Page (Key Codes)
    0x19, 0x00,  //   Usage Minimum (0)
    0x29, 0x65,  //   Usage Maximum (101)
    0x81, 0x00,  //   Input (Data, Array) - 6 keycodes
    0xC0         // End Collection
};

BLEServer* g_ble_server = nullptr;
BLEHIDDevice* g_ble_hid = nullptr;
BLECharacteristic* g_ble_input = nullptr;
BLECharacteristic* g_ble_output = nullptr;

bool g_ble_enabled = false;
bool g_ble_stopping = false;
volatile bool g_ble_connected = false;
volatile bool g_ble_encrypted = false;
volatile uint16_t g_ble_conn_handle = BLE_HS_CONN_HANDLE_NONE;
volatile uint8_t g_ble_leds = 0;
std::string g_ble_peer_addr;

class KbBleServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer*, ble_gap_conn_desc* desc) override {
        g_ble_connected = true;
        if (desc) {
            g_ble_conn_handle = desc->conn_handle;
            g_ble_encrypted = (desc->sec_state.encrypted != 0);
            BLEAddress addr(desc->peer_id_addr);
            g_ble_peer_addr = addr.toString().c_str();
        }
    }

    void onDisconnect(BLEServer*, ble_gap_conn_desc*) override {
        g_ble_connected = false;
        g_ble_encrypted = false;
        g_ble_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        g_ble_peer_addr.clear();
        g_ble_leds = 0;
        if (g_ble_enabled && !g_ble_stopping) {
            BLEDevice::startAdvertising();
        }
    }
};

class KbBleSecurityCallbacks : public BLESecurityCallbacks {
    bool onSecurityRequest() override {
        return true;
    }

    void onAuthenticationComplete(ble_gap_conn_desc* desc) override {
        if (desc) {
            g_ble_encrypted = (desc->sec_state.encrypted != 0);
        }
    }

    uint32_t onPassKeyRequest() override {
        return 0;
    }

    void onPassKeyNotify(uint32_t) override {}

    bool onConfirmPIN(uint32_t) override {
        return true;
    }
};

class KbBleOutputCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic* chr) override {
        if (!chr) return;
        size_t len = chr->getLength();
        uint8_t* data = chr->getData();
        if (len >= 1 && data) {
            g_ble_leds = data[0];
        }
    }
};

KbBleServerCallbacks g_server_cb;
KbBleSecurityCallbacks g_security_cb;
KbBleOutputCallbacks g_output_cb;

hid_kb::LedState decodeLedByte(uint8_t leds) {
    hid_kb::LedState st;
    st.num_lock = (leds & 0x01) != 0;
    st.caps_lock = (leds & 0x02) != 0;
    st.scroll_lock = (leds & 0x04) != 0;
    return st;
}

}  // namespace

namespace hid_kb {

void initUsb() {
    static bool initialized = false;
    if (initialized) return;
    initialized = true;

    if (!g_usb_kbd) {
        g_usb_kbd = new USBHIDKeyboard();
    }
    if (!g_usb_cdc) {
        g_usb_cdc = new USBCDC(0);
    }

    USB.onEvent(usbEventCallback);
    g_usb_kbd->onEvent(usbHidLedCallback);
    g_usb_cdc->begin(115200);
    g_usb_kbd->begin();
    USB.begin();
    g_usb_mounted = static_cast<bool>(USB);
    g_usb_suspended = false;
}

bool isUsbConnected() {
    if (!g_usb_kbd) return false;
    return (g_usb_mounted || static_cast<bool>(USB)) && !g_usb_suspended;
}

bool startBle(uint8_t battery_pct) {
    if (g_ble_enabled) {
        return true;
    }
    g_ble_stopping = false;
    g_ble_connected = false;
    g_ble_encrypted = false;
    g_ble_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    g_ble_peer_addr.clear();
    g_ble_leds = 0;

    if (!BLEDevice::init(BLE_DEVICE_NAME)) {
        return false;
    }

    // 使用 "Just Works" + Bonding，兼容 Windows / macOS / iOS / Android / Linux
    BLESecurity::setCapability(ESP_IO_CAP_NONE);
    BLESecurity::setAuthenticationMode(true, false, true);
    BLESecurity::setForceAuthentication(true);
    BLEDevice::setSecurityCallbacks(&g_security_cb);

    g_ble_server = BLEDevice::createServer();
    if (!g_ble_server) {
        BLEDevice::deinit(false);
        return false;
    }
    g_ble_server->setCallbacks(&g_server_cb);
    g_ble_server->advertiseOnDisconnect(false);

    g_ble_hid = new BLEHIDDevice(g_ble_server);
    g_ble_hid->manufacturer()->setValue("M5Stack Cardputer-Adv");
    g_ble_hid->pnp(0x02, 0xe502, 0xa111, 0x0210);
    g_ble_hid->hidInfo(0x00, 0x01);

    g_ble_hid->reportMap(const_cast<uint8_t*>(kKeyboardReportMap), sizeof(kKeyboardReportMap));
    g_ble_input = g_ble_hid->inputReport(1);
    g_ble_output = g_ble_hid->outputReport(1);
    if (g_ble_output) {
        g_ble_output->setCallbacks(&g_output_cb);
    }
    g_ble_hid->bootInput();
    g_ble_hid->bootOutput();
    g_ble_hid->setBatteryLevel(battery_pct > 100 ? 100 : battery_pct);
    g_ble_hid->startServices();

    BLEAdvertising* adv = BLEDevice::getAdvertising();
    if (adv) {
        adv->setAppearance(HID_KEYBOARD);
        adv->addServiceUUID(g_ble_hid->hidService()->getUUID());
        adv->setScanResponse(true);
        adv->setMinPreferred(0x06);
        adv->setMaxPreferred(0x12);
    }
    BLEDevice::startAdvertising();

    g_ble_enabled = true;
    return true;
}

void stopBle() {
    if (!g_ble_enabled && !BLEDevice::getInitialized()) {
        return;
    }
    g_ble_stopping = true;

    if (g_ble_connected) {
        releaseAll(Transport::BLE);
        delay(20);
        disconnectBle();
        delay(40);
    }

    BLEDevice::stopAdvertising();
    // 传入 release_memory=false 以允许后续在无需重启的情况下重新启用 BLE
    BLEDevice::deinit(false);

    delete g_ble_hid;
    g_ble_hid = nullptr;
    g_ble_server = nullptr;
    g_ble_input = nullptr;
    g_ble_output = nullptr;

    g_ble_enabled = false;
    g_ble_stopping = false;
    g_ble_connected = false;
    g_ble_encrypted = false;
    g_ble_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    g_ble_peer_addr.clear();
    g_ble_leds = 0;
}

bool isBleEnabled() {
    return g_ble_enabled;
}

bool isBleConnected() {
    return g_ble_enabled && g_ble_connected;
}

bool isBleEncrypted() {
    return g_ble_enabled && g_ble_connected && g_ble_encrypted;
}

std::string blePeerAddress() {
    return g_ble_peer_addr;
}

void disconnectBle() {
    if (!g_ble_enabled || !g_ble_server || !g_ble_connected) return;
    if (g_ble_conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        g_ble_server->disconnect(g_ble_conn_handle);
    }
}

int getBleBondCount() {
    if (!g_ble_enabled) {
        return -1;
    }
    int count = 0;
    ble_addr_t peers[16];
    int rc = ble_store_util_bonded_peers(peers, &count, 16);
    if (rc != 0) {
        return 0;
    }
    return count;
}

bool clearBleBonds() {
    bool was_enabled = g_ble_enabled;
    if (!was_enabled) {
        if (!BLEDevice::init(BLE_DEVICE_NAME)) {
            return false;
        }
    } else if (g_ble_connected) {
        disconnectBle();
        delay(50);
    }

    int rc = ble_store_clear();

    if (!was_enabled) {
        BLEDevice::deinit(false);
    } else {
        BLEDevice::startAdvertising();
    }
    return rc == 0;
}

void updateBleBattery(uint8_t pct) {
    if (!g_ble_enabled || !g_ble_hid) return;
    g_ble_hid->setBatteryLevel(pct > 100 ? 100 : pct);
}

bool isConnected(Transport mode) {
    return (mode == Transport::USB) ? isUsbConnected() : isBleConnected();
}

bool sendReport(Transport mode, const HidKeyReport& report) {
    if (mode == Transport::USB) {
        if (!g_usb_kbd || !isUsbConnected()) return false;
        KeyReport kr = {};
        kr.modifiers = report.modifiers;
        kr.reserved = report.reserved;
        std::memcpy(kr.keys, report.keys, sizeof(kr.keys));
        g_usb_kbd->sendReport(&kr);
        return true;
    }

    if (!isBleConnected() || !g_ble_input) return false;
    uint8_t buf[8] = {
        report.modifiers, report.reserved,
        report.keys[0], report.keys[1], report.keys[2],
        report.keys[3], report.keys[4], report.keys[5],
    };
    g_ble_input->setValue(buf, sizeof(buf));
    g_ble_input->notify();
    return true;
}

void releaseAll(Transport mode) {
    HidKeyReport empty;
    sendReport(mode, empty);
}

LedState getLedState(Transport mode) {
    return decodeLedByte((mode == Transport::USB) ? g_usb_leds : g_ble_leds);
}

}  // namespace hid_kb
