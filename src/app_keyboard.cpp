/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 *
 * USB Wired & BLE HID Keyboard UI + Matrix-to-HID mapper.
 * Uses M5Cardputer TCA8418KeyboardReader (MIT).
 *
 * Note: Keep this file free of <USBHIDKeyboard.h> and <BLEHIDDevice.h>
 * to avoid KEY_* macro collisions with M5Cardputer/Keyboard_def.h.
 */
#include "app_keyboard.h"

#include <M5Cardputer.h>
#include <WiFi.h>

#include <cctype>
#include <cstdio>
#include <string>

#include "app_alarm.h"
#include "config.h"
#include "hid_keyboard.h"
#include "ui_common.h"
#include "usb_role.h"

namespace {

constexpr uint8_t kModLeftCtrl  = 0x01;
constexpr uint8_t kModLeftShift = 0x02;
constexpr uint8_t kModLeftAlt   = 0x04;
constexpr uint8_t kModLeftGui   = 0x08;

// Cardputer-Adv 4x14 物理坐标对应的基础 USB HID Usage ID (Page 0x07)
// 修饰键 (Ctrl/Shift/Alt/Opt) 与 Fn 为 0，在构建报告时单独处理
constexpr uint8_t kBaseHidUsage[4][14] = {
    {0x35, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A},
    {0x2B, 0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C, 0x12, 0x13, 0x2F, 0x30, 0x31},
    {0x00, 0x00, 0x04, 0x16, 0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33, 0x34, 0x28},
    {0x00, 0x00, 0x00, 0x1D, 0x1B, 0x06, 0x19, 0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0x2C},
};

// Fn 组合层：Esc / F1-F12 / Delete / CapsLock / Home/PgUp/End/PgDn/Ins/PrtSc / 方向键
constexpr uint8_t kFnHidUsage[4][14] = {
    {0x29, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x4C},
    {0x39, 0x4A, 0x4B, 0x4D, 0x4E, 0x49, 0x00, 0x00, 0x00, 0x00, 0x46, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x52, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x51, 0x4F, 0x00},
};

const char* hidUsageName(uint8_t usage) {
    if (usage >= 0x04 && usage <= 0x1D) {
        static char letter[2] = {0, 0};
        letter[0] = static_cast<char>('A' + (usage - 0x04));
        return letter;
    }
    if (usage >= 0x1E && usage <= 0x26) {
        static char digit[2] = {0, 0};
        digit[0] = static_cast<char>('1' + (usage - 0x1E));
        return digit;
    }
    if (usage >= 0x3A && usage <= 0x45) {
        static char fkey[4];
        std::snprintf(fkey, sizeof(fkey), "F%u", static_cast<unsigned>(usage - 0x3A + 1));
        return fkey;
    }
    switch (usage) {
        case 0x27: return "0";
        case 0x28: return "Enter";
        case 0x29: return "Esc";
        case 0x2A: return "Bksp";
        case 0x2B: return "Tab";
        case 0x2C: return "Space";
        case 0x2D: return "-";
        case 0x2E: return "=";
        case 0x2F: return "[";
        case 0x30: return "]";
        case 0x31: return "\\";
        case 0x33: return ";";
        case 0x34: return "'";
        case 0x35: return "`";
        case 0x36: return ",";
        case 0x37: return ".";
        case 0x38: return "/";
        case 0x39: return "Caps";
        case 0x46: return "PrtSc";
        case 0x49: return "Ins";
        case 0x4A: return "Home";
        case 0x4B: return "PgUp";
        case 0x4C: return "Del";
        case 0x4D: return "End";
        case 0x4E: return "PgDn";
        case 0x4F: return "Right";
        case 0x50: return "Left";
        case 0x51: return "Down";
        case 0x52: return "Up";
        default: return "?";
    }
}

std::string formatReportLabel(const hid_kb::HidKeyReport& r) {
    std::string out;
    auto appendPart = [&out](const char* p) {
        if (!out.empty()) out += '+';
        out += p;
    };
    if (r.modifiers & kModLeftCtrl) appendPart("Ctrl");
    if (r.modifiers & kModLeftShift) appendPart("Shift");
    if (r.modifiers & kModLeftAlt) appendPart("Alt");
    if (r.modifiers & kModLeftGui) appendPart("Win/Cmd");
    for (int i = 0; i < 6; ++i) {
        if (r.keys[i] == 0) break;
        appendPart(hidUsageName(r.keys[i]));
    }
    return out.empty() ? "(none)" : out;
}

hid_kb::HidKeyReport buildHidReportFromMatrix(bool& out_fn_held) {
    hid_kb::HidKeyReport rep;
    out_fn_held = false;

    const auto& keys = M5Cardputer.Keyboard.keyList();
    // 第一轮先识别修饰键与 Fn 状态
    for (const auto& pt : keys) {
        if (pt.x < 0 || pt.x >= 14 || pt.y < 0 || pt.y >= 4) continue;
        if (pt.y == 2 && pt.x == 0) out_fn_held = true;
        else if (pt.y == 3 && pt.x == 0) rep.modifiers |= kModLeftCtrl;
        else if (pt.y == 2 && pt.x == 1) rep.modifiers |= kModLeftShift;
        else if (pt.y == 3 && pt.x == 2) rep.modifiers |= kModLeftAlt;
        else if (pt.y == 3 && pt.x == 1) rep.modifiers |= kModLeftGui;
    }

    // 第二轮填充最多 6 个普通按键 Usage ID
    int idx = 0;
    for (const auto& pt : keys) {
        if (pt.x < 0 || pt.x >= 14 || pt.y < 0 || pt.y >= 4) continue;
        if ((pt.y == 2 && pt.x == 0) || (pt.y == 3 && pt.x == 0) ||
            (pt.y == 2 && pt.x == 1) || (pt.y == 3 && pt.x == 2) ||
            (pt.y == 3 && pt.x == 1)) {
            continue;
        }
        uint8_t usage = out_fn_held ? kFnHidUsage[pt.y][pt.x] : kBaseHidUsage[pt.y][pt.x];
        if (usage == 0 && out_fn_held) {
            usage = kBaseHidUsage[pt.y][pt.x];
        }
        if (usage == 0) continue;

        bool dup = false;
        for (int i = 0; i < idx; ++i) {
            if (rep.keys[i] == usage) {
                dup = true;
                break;
            }
        }
        if (!dup && idx < 6) {
            rep.keys[idx++] = usage;
        }
    }
    return rep;
}

void drawActiveKeyboardScreen(hid_kb::Transport mode, bool connected, bool fn_held,
                              const hid_kb::HidKeyReport& current_rep,
                              const std::string& last_label) {
    auto& cv = ui::canvas();
    cv.fillScreen(cfg::COL_BG);
    ui::drawHeader(mode == hid_kb::Transport::USB ? "USB Keyboard" : "BLE Keyboard");

    cv.setTextDatum(top_left);
    if (connected) {
        cv.fillRoundRect(6, 25, 86, 15, 3, cfg::COL_GREEN);
        cv.setTextColor(cfg::COL_BG, cfg::COL_GREEN);
        cv.drawString("ACTIVE", 12, 29);
    } else {
        cv.fillRoundRect(6, 25, 108, 15, 3, cfg::COL_RED);
        cv.setTextColor(cfg::COL_WHITE, cfg::COL_RED);
        cv.drawString("DISCONNECTED", 12, 29);
    }

    hid_kb::LedState leds = hid_kb::getLedState(mode);
    int badge_x = 148;
    if (leds.caps_lock) {
        cv.fillRoundRect(badge_x, 25, 38, 15, 3, cfg::COL_ORANGE);
        cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
        cv.drawString("CAPS", badge_x + 7, 29);
    } else {
        cv.drawRoundRect(badge_x, 25, 38, 15, 3, cfg::COL_DIM);
        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        cv.drawString("CAPS", badge_x + 7, 29);
    }

    int num_x = 192;
    if (leds.num_lock) {
        cv.fillRoundRect(num_x, 25, 38, 15, 3, cfg::COL_CYAN);
        cv.setTextColor(cfg::COL_BG, cfg::COL_CYAN);
        cv.drawString("NUM", num_x + 10, 29);
    } else {
        cv.drawRoundRect(num_x, 25, 38, 15, 3, cfg::COL_DIM);
        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        cv.drawString("NUM", num_x + 10, 29);
    }

    // 实时按键显示区
    cv.drawRoundRect(6, 45, 228, 34, 3, cfg::COL_DIM);
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString(fn_held ? "Key [FN]:" : "Key:", 12, 50);

    bool has_live = (current_rep.modifiers != 0 || current_rep.keys[0] != 0);
    std::string shown = has_live ? formatReportLabel(current_rep) : last_label;
    cv.setTextColor(has_live ? cfg::COL_CYAN : cfg::COL_CREAM, cfg::COL_BG);
    cv.drawString(ui::fitCols(shown, 26).c_str(), 72, 50);

    std::string mod_line = "Opt=Win/Cmd  Ctrl/Shift/Alt=Direct";
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString(mod_line.c_str(), 12, 65);

    // Fn 功能层说明
    cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
    cv.drawString("Fn+` :Esc  Fn+;.,/:Arrows  Fn+Del", 6, 85);
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString("Fn+1..=:F1-F12  Fn+Q/W/E/R:Hm/Pg/End", 6, 99);

    ui::drawHints("ALL KEYS -> HOST", "BtnG0: EXIT");
    cv.pushSprite(0, 0);
}

void runActiveInputLoop(hid_kb::Transport mode) {
    ui::waitKeyRelease();
    hid_kb::releaseAll(mode);

    hid_kb::HidKeyReport prev_rep;
    bool prev_connected = hid_kb::isConnected(mode);
    bool prev_fn = false;
    hid_kb::LedState prev_leds = hid_kb::getLedState(mode);
    std::string last_label = "(ready)";
    bool dirty = true;
    uint32_t last_redraw_ms = 0;
    uint32_t last_bat_ms = millis();

    while (true) {
        app_alarm::checkBackground();
        M5Cardputer.update();

        // 从 TCA8418 FIFO 多排空几个事件，避免快速连打时丢失或滞后
        for (int i = 0; i < 8; ++i) {
            M5Cardputer.Keyboard.updateKeyList();
        }

        // 仅使用物理 BtnG0 退出键盘输入模式；其余键盘输入全部透传
        if (M5Cardputer.BtnA.wasPressed()) {
            hid_kb::releaseAll(mode);
            ui::waitKeyRelease();
            return;
        }

        bool connected = hid_kb::isConnected(mode);
        if (!connected && prev_connected) {
            prev_rep = hid_kb::HidKeyReport{};
            dirty = true;
        } else if (connected && !prev_connected) {
            hid_kb::releaseAll(mode);
            prev_rep = hid_kb::HidKeyReport{};
            dirty = true;
        }
        prev_connected = connected;

        bool fn_held = false;
        hid_kb::HidKeyReport cur_rep = buildHidReportFromMatrix(fn_held);
        if (cur_rep != prev_rep) {
            if (connected) {
                hid_kb::sendReport(mode, cur_rep);
            }
            if (cur_rep.modifiers != 0 || cur_rep.keys[0] != 0) {
                last_label = formatReportLabel(cur_rep);
            }
            prev_rep = cur_rep;
            dirty = true;
        }

        hid_kb::LedState leds = hid_kb::getLedState(mode);
        if (fn_held != prev_fn || leds.caps_lock != prev_leds.caps_lock ||
            leds.num_lock != prev_leds.num_lock || leds.scroll_lock != prev_leds.scroll_lock) {
            prev_fn = fn_held;
            prev_leds = leds;
            dirty = true;
        }

        uint32_t now = millis();
        if (mode == hid_kb::Transport::BLE && connected && (now - last_bat_ms >= 30000)) {
            last_bat_ms = now;
            hid_kb::updateBleBattery(static_cast<uint8_t>(ui::readBatteryPct()));
        }

        if (dirty || (now - last_redraw_ms >= 1000)) {
            drawActiveKeyboardScreen(mode, connected, fn_held, cur_rep, last_label);
            dirty = false;
            last_redraw_ms = now;
        }

        delay(3);
    }
}

// 连接成功后的通用确认提示：“是否进入键盘输入模式，如需退出请按 BtnG0”
// 返回 true 表示用户确认进入，false 表示主动取消；若连接意外断开则 *out_lost_conn=true
bool promptEnterKeyboardMode(hid_kb::Transport mode, bool* out_lost_conn) {
    *out_lost_conn = false;
    ui::waitKeyRelease();

    while (true) {
        if (!hid_kb::isConnected(mode)) {
            *out_lost_conn = true;
            return false;
        }

        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader(mode == hid_kb::Transport::USB ? "USB Connected" : "BLE Connected");

        cv.setTextDatum(top_left);
        cv.setTextColor(cfg::COL_GREEN, cfg::COL_BG);
        if (mode == hid_kb::Transport::USB) {
            cv.drawString("USB Host Connected", 8, 28);
        } else {
            std::string line = "BLE Host: " + hid_kb::blePeerAddress();
            cv.drawString(ui::fitCols(line, 37).c_str(), 8, 28);
        }

        cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
        cv.drawString("Enter keyboard input mode?", 8, 48);

        cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
        cv.drawString("All keys will be sent to host.", 8, 68);
        cv.setTextColor(cfg::COL_CYAN, cfg::COL_BG);
        cv.drawString("Press BtnG0 to exit input mode.", 8, 84);

        ui::drawHints("Y / Enter: Enter", "N / ` / G0: Back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return false;
        }
        if (k.enter) {
            ui::waitKeyRelease();
            return true;
        }
        if (k.ch != 0) {
            char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch)));
            if (lc == 'y') {
                ui::waitKeyRelease();
                return true;
            }
            if (lc == 'n') {
                ui::waitKeyRelease();
                return false;
            }
        }
        delay(25);
    }
}

void runUsbKeyboardFlow() {
    ui::waitKeyRelease();
    while (true) {
        if (!hid_kb::isUsbConnected()) {
            auto& cv = ui::canvas();
            cv.fillScreen(cfg::COL_BG);
            ui::drawHeader("USB Keyboard");

            cv.setTextDatum(top_left);
            cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
            cv.drawString("Please connect USB-C cable", 8, 32);
            cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            cv.drawString("to a computer or USB host.", 8, 50);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Status: Waiting for USB mount...", 8, 74);

            ui::drawHints("Auto-detecting USB", "` / G0 back");
            cv.pushSprite(0, 0);

            KeyInput k = ui::pollInput();
            if (k.esc || k.btn_g0) {
                ui::waitKeyRelease();
                return;
            }
            delay(25);
            continue;
        }

        bool lost_conn = false;
        if (promptEnterKeyboardMode(hid_kb::Transport::USB, &lost_conn)) {
            runActiveInputLoop(hid_kb::Transport::USB);
            return;
        }
        if (!lost_conn) {
            return;
        }
    }
}

void runBleKeyboardFlow() {
    bool ble_was_off = !hid_kb::isBleEnabled();
    if (!hid_kb::startBle(static_cast<uint8_t>(ui::readBatteryPct()))) {
        ui::showToast("BLE Error", "Failed to start BLE HID", "Check memory / reboot", cfg::COL_RED);
        return;
    }

    ui::waitKeyRelease();
    while (true) {
        if (!hid_kb::isBleConnected()) {
            auto& cv = ui::canvas();
            cv.fillScreen(cfg::COL_BG);
            ui::drawHeader("BLE Keyboard");

            cv.setTextDatum(top_left);
            cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
            cv.drawString("Please pair & connect Bluetooth", 8, 28);
            cv.setTextColor(cfg::COL_CYAN, cfg::COL_BG);
            cv.drawString(("Name: " + std::string(hid_kb::BLE_DEVICE_NAME)).c_str(), 8, 46);

            int bonds = hid_kb::getBleBondCount();
            std::string st_line = "Advertising...  Bonded: " +
                                  (bonds >= 0 ? std::to_string(bonds) : std::string("0"));
            cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            cv.drawString(st_line.c_str(), 8, 64);

            if (WiFi.status() == WL_CONNECTED) {
                cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
                cv.drawString("Note: Wi-Fi active (shared 2.4G)", 8, 84);
            } else {
                cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
                cv.drawString("Waiting for host connection...", 8, 84);
            }

            ui::drawHints("C clear bonds", "` / G0 back");
            cv.pushSprite(0, 0);

            KeyInput k = ui::pollInput();
            if (k.esc || k.btn_g0) {
                if (ble_was_off && !hid_kb::isBleConnected()) {
                    hid_kb::stopBle();
                }
                ui::waitKeyRelease();
                return;
            }
            if (k.ch == 'c' || k.ch == 'C') {
                if (ui::promptConfirm("Clear BLE Bonds?", "Remove all paired hosts",
                                      "You will need to re-pair.", "")) {
                    hid_kb::clearBleBonds();
                    ui::showToast("BLE Bonds Cleared", "Advertising restarted", "", cfg::COL_GREEN);
                }
                ui::waitKeyRelease();
            }
            delay(25);
            continue;
        }

        bool lost_conn = false;
        if (promptEnterKeyboardMode(hid_kb::Transport::BLE, &lost_conn)) {
            runActiveInputLoop(hid_kb::Transport::BLE);
            return;
        }
        if (!lost_conn) {
            return;
        }
    }
}

}  // namespace

void runKeyboardApp() {
    int cursor = 0;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("HID Keyboard");

        bool host_mode = usb_role::isHostMode();
        std::string usb_status = host_mode ? "[Host Mode]"
                                           : (hid_kb::isUsbConnected() ? "[Connected]" : "[Unplugged]");
        std::string ble_status = "[Off]";
        if (hid_kb::isBleConnected()) ble_status = "[Connected]";
        else if (hid_kb::isBleEnabled()) ble_status = "[Adv]";

        const std::string labels[2] = {
            "1. USB Wired   " + usb_status,
            "2. Bluetooth   " + ble_status,
        };

        for (int i = 0; i < 2; ++i) {
            int y = 32 + i * 24;
            if (i == cursor) {
                cv.fillRect(6, y - 2, 228, 19, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(labels[i].c_str(), 12, y + 3);
        }

        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        cv.drawString("Act as a USB or BLE HID keyboard", 10, 88);
        ui::drawHints("Enter / 1-2 select", "` / G0 back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }

        int open_idx = -1;
        if (k.up || k.down) cursor = 1 - cursor;
        else if (k.enter) open_idx = cursor;
        else if (k.ch == '1' || k.ch == '2') {
            cursor = k.ch - '1';
            open_idx = cursor;
        }

        if (open_idx == 0) {
            if (host_mode) {
                ui::showToast("USB Host Mode", "USB Keyboard requires Device mode.",
                              "Exit Serial Console to reboot.", cfg::COL_YELLOW);
            } else {
                runUsbKeyboardFlow();
            }
            ui::waitKeyRelease();
        } else if (open_idx == 1) {
            runBleKeyboardFlow();
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

void runBluetoothSettingsApp() {
    ui::waitKeyRelease();
    while (true) {
        bool enabled = hid_kb::isBleEnabled();
        bool connected = hid_kb::isBleConnected();

        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Bluetooth (BLE)");

        cv.setTextDatum(top_left);
        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        cv.drawString("State:", 8, 28);
        if (connected) {
            cv.setTextColor(cfg::COL_GREEN, cfg::COL_BG);
            cv.drawString("Connected", 56, 28);
        } else if (enabled) {
            cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
            cv.drawString("Advertising", 56, 28);
        } else {
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("OFF", 56, 28);
        }

        cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
        cv.drawString(("Name:  " + std::string(hid_kb::BLE_DEVICE_NAME)).c_str(), 8, 44);

        if (connected) {
            std::string peer = "Peer:  " + hid_kb::blePeerAddress();
            cv.setTextColor(cfg::COL_CYAN, cfg::COL_BG);
            cv.drawString(ui::fitCols(peer, 37).c_str(), 8, 60);
        } else if (enabled) {
            int bonds = hid_kb::getBleBondCount();
            std::string b_str = "Bonds: " + (bonds >= 0 ? std::to_string(bonds) : std::string("0"));
            cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            cv.drawString(b_str.c_str(), 8, 60);
        } else {
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Press Enter/T to enable BLE HID", 8, 60);
        }

        if (WiFi.status() == WL_CONNECTED) {
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Wi-Fi active: 2.4GHz RF shared", 8, 78);
        }

        cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
        if (connected) {
            cv.drawString("K:Input Mode  D:Disconn  C:Clear", 8, 96);
        } else {
            cv.drawString("Enter/T:Toggle  C:Clear Bonds", 8, 96);
        }

        ui::drawHints(enabled ? "T:Turn OFF" : "T:Turn ON", "` / G0 back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch)));
        if (k.enter || lc == 't') {
            if (enabled) {
                hid_kb::stopBle();
            } else {
                if (!hid_kb::startBle(static_cast<uint8_t>(ui::readBatteryPct()))) {
                    ui::showToast("BLE Error", "Failed to start BLE HID", "", cfg::COL_RED);
                }
            }
            ui::waitKeyRelease();
        } else if (lc == 'd' && connected) {
            hid_kb::disconnectBle();
            ui::waitKeyRelease();
        } else if (lc == 'c') {
            if (ui::promptConfirm("Clear BLE Bonds?", "Remove all paired hosts",
                                  "You will need to re-pair.", "")) {
                hid_kb::clearBleBonds();
                ui::showToast("BLE Bonds Cleared", "Paired hosts removed", "", cfg::COL_GREEN);
            }
            ui::waitKeyRelease();
        } else if (lc == 'k' && connected) {
            bool lost_conn = false;
            if (promptEnterKeyboardMode(hid_kb::Transport::BLE, &lost_conn)) {
                runActiveInputLoop(hid_kb::Transport::BLE);
            }
            ui::waitKeyRelease();
        }
        delay(25);
    }
}
