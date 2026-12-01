/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 */
#include "app_serial.h"

#include <LittleFS.h>
#include <M5Cardputer.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "app_alarm.h"
#include "config.h"
#include "session_logger.h"
#include "term_ui.h"
#include "time_sync.h"
#include "ui_common.h"
#include "usb_serial_host.h"

namespace {

constexpr size_t kMaxProfiles = 16;
constexpr uint32_t kBaudPresets[] = {
    1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600
};
constexpr size_t kBaudPresetCount = sizeof(kBaudPresets) / sizeof(kBaudPresets[0]);

struct SerialStoreConfig {
    int active_idx = 0;
    bool log_enabled = false;
    std::vector<SerialProfile> profiles;
};

std::string sanitizeName(const std::string& raw) {
    std::string out;
    for (char c : raw) {
        if (c == '\t' || c == '\r' || c == '\n') out.push_back(' ');
        else if (c >= 0x20 && c < 0x7F) out.push_back(c);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.empty()) out = "Profile";
    if (out.size() > 23) out.resize(23);
    return out;
}

const char* newlineLabel(uint8_t nl) {
    if (nl == 1) return "CRLF";
    if (nl == 2) return "LF";
    return "CR";
}

const char* parityLabel(char p) {
    if (p == 'E') return "E (Even)";
    if (p == 'O') return "O (Odd)";
    return "N (None)";
}

std::vector<SerialProfile> defaultProfiles() {
    SerialProfile p1;
    p1.name = "Generic 9600 8N1";
    p1.baud = 9600;

    SerialProfile p2;
    p2.name = "Generic 115200 8N1";
    p2.baud = 115200;
    return {p1, p2};
}

std::vector<std::string> splitTabs(const std::string& line) {
    std::vector<std::string> cols;
    size_t start = 0;
    while (start <= line.size()) {
        size_t pos = line.find('\t', start);
        if (pos == std::string::npos) {
            cols.push_back(line.substr(start));
            break;
        }
        cols.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    return cols;
}

void saveSerialConfig(const SerialStoreConfig& cfg) {
    File f = LittleFS.open(cfg::FILE_SERIAL, "w");
    if (!f) return;
    int active = cfg.active_idx;
    if (active < 0 || active >= static_cast<int>(cfg.profiles.size())) {
        active = 0;
    }
    f.printf("ACTIVE=%d\n", active);
    f.printf("LOG=%d\n", cfg.log_enabled ? 1 : 0);
    for (const auto& p : cfg.profiles) {
        char par = (p.parity == 'E' || p.parity == 'O') ? p.parity : 'N';
        f.printf("P\t%s\t%lu\t%u\t%c\t%u\t%u\t%u\t%u\n",
                 sanitizeName(p.name).c_str(),
                 static_cast<unsigned long>(p.baud ? p.baud : 9600),
                 static_cast<unsigned>(p.data_bits >= 5 && p.data_bits <= 8 ? p.data_bits : 8),
                 par,
                 static_cast<unsigned>(p.stop_bits == 2 ? 2 : 1),
                 p.flow_ctrl ? 1U : 0U,
                 static_cast<unsigned>(p.tx_newline <= 2 ? p.tx_newline : 0),
                 p.local_echo ? 1U : 0U);
    }
    f.close();
}

SerialStoreConfig loadSerialConfig() {
    SerialStoreConfig cfg;
    if (LittleFS.exists(cfg::FILE_SERIAL)) {
        File f = LittleFS.open(cfg::FILE_SERIAL, "r");
        if (f) {
            while (f.available()) {
                String line_s = f.readStringUntil('\n');
                std::string line = line_s.c_str();
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                    line.pop_back();
                }
                if (line.empty()) continue;

                if (line.rfind("ACTIVE=", 0) == 0) {
                    cfg.active_idx = std::atoi(line.substr(7).c_str());
                } else if (line.rfind("LOG=", 0) == 0) {
                    cfg.log_enabled = (std::atoi(line.substr(4).c_str()) != 0);
                } else if (line.rfind("P\t", 0) == 0 && cfg.profiles.size() < kMaxProfiles) {
                    auto cols = splitTabs(line);
                    if (cols.size() >= 9) {
                        SerialProfile p;
                        p.name = sanitizeName(cols[1]);
                        unsigned long b = std::strtoul(cols[2].c_str(), nullptr, 10);
                        p.baud = (b >= 300 && b <= 3000000) ? static_cast<uint32_t>(b) : 9600;
                        int db = std::atoi(cols[3].c_str());
                        p.data_bits = (db >= 5 && db <= 8) ? static_cast<uint8_t>(db) : 8;
                        char par = cols[4].empty() ? 'N' : static_cast<char>(std::toupper(static_cast<unsigned char>(cols[4][0])));
                        p.parity = (par == 'E' || par == 'O') ? par : 'N';
                        p.stop_bits = (std::atoi(cols[5].c_str()) == 2) ? 2 : 1;
                        p.flow_ctrl = (std::atoi(cols[6].c_str()) != 0);
                        int nl = std::atoi(cols[7].c_str());
                        p.tx_newline = (nl >= 0 && nl <= 2) ? static_cast<uint8_t>(nl) : 0;
                        p.local_echo = (std::atoi(cols[8].c_str()) != 0);
                        cfg.profiles.push_back(p);
                    }
                }
            }
            f.close();
        }
    }

    if (cfg.profiles.empty()) {
        cfg.profiles = defaultProfiles();
        cfg.active_idx = 0;
        saveSerialConfig(cfg);
    }
    if (cfg.active_idx < 0 || cfg.active_idx >= static_cast<int>(cfg.profiles.size())) {
        cfg.active_idx = 0;
    }
    return cfg;
}

uint32_t stepBaudPreset(uint32_t cur, int dir) {
    if (dir > 0) {
        for (size_t i = 0; i < kBaudPresetCount; ++i) {
            if (kBaudPresets[i] > cur) return kBaudPresets[i];
        }
        return kBaudPresets[0];
    }
    for (size_t i = kBaudPresetCount; i > 0; --i) {
        if (kBaudPresets[i - 1] < cur) return kBaudPresets[i - 1];
    }
    return kBaudPresets[kBaudPresetCount - 1];
}

bool editProfileDialog(SerialProfile& p, bool is_new) {
    int cursor = 0;
    int scroll = 0;
    constexpr int kFields = 8;
    constexpr int kMaxVis = 5;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader(is_new ? "New Serial Profile" : "Edit Serial Profile");

        const char* labels[kFields] = {
            "Name", "Baud", "Data Bits", "Parity", "Stop Bits", "TX Newline", "Local Echo", "[ Save Profile ]"
        };
        std::string vals[kFields] = {
            p.name,
            std::to_string(p.baud),
            std::to_string(p.data_bits),
            parityLabel(p.parity),
            std::to_string(p.stop_bits),
            newlineLabel(p.tx_newline),
            p.local_echo ? "ON" : "OFF",
            ""
        };

        for (int i = 0; i < kMaxVis && (scroll + i) < kFields; ++i) {
            int idx = scroll + i;
            int y = 26 + i * 18;
            bool sel = (idx == cursor);
            if (sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(idx == 7 ? cfg::COL_GREEN : cfg::COL_CREAM, cfg::COL_BG);
            }
            std::string row = labels[idx];
            if (!vals[idx].empty()) {
                row += ": " + vals[idx];
            }
            cv.drawString(ui::fitCols(row, 37).c_str(), 8, y + 2);
        }

        const char* hint_l = (cursor >= 1 && cursor <= 6) ? ",/. step  Enter edit" : "Enter edit/save";
        ui::drawHints(hint_l, "S save  ` cancel");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;

        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return false;
        }
        if (k.up) {
            cursor = (cursor - 1 + kFields) % kFields;
            if (cursor < scroll) scroll = cursor;
            if (cursor >= scroll + kMaxVis) scroll = kFields - kMaxVis;
        } else if (k.down) {
            cursor = (cursor + 1) % kFields;
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
            if (cursor < scroll) scroll = 0;
        } else if (lc == 's' || (k.enter && cursor == 7)) {
            p.name = sanitizeName(p.name);
            ui::waitKeyRelease();
            return true;
        } else if (cursor == 0 && k.enter) {
            std::string nm = p.name;
            if (ui::promptText("Profile Name", "Max 23 chars", nm, false, 23)) {
                p.name = sanitizeName(nm);
            }
            ui::waitKeyRelease();
        } else if (cursor == 1 && (k.left || k.right)) {
            p.baud = stepBaudPreset(p.baud, k.right ? 1 : -1);
        } else if (cursor == 1 && k.enter) {
            std::string bs = std::to_string(p.baud);
            if (ui::promptText("Baud Rate", "300 - 3000000 (e.g. 9600)", bs, false, 7)) {
                unsigned long v = std::strtoul(bs.c_str(), nullptr, 10);
                if (v >= 300 && v <= 3000000) {
                    p.baud = static_cast<uint32_t>(v);
                } else {
                    ui::showToast("Invalid Baud", "Allowed: 300 - 3000000", "", cfg::COL_RED);
                }
            }
            ui::waitKeyRelease();
        } else if (cursor == 2 && (k.left || k.right || k.enter || k.ch == ' ')) {
            int delta = k.left ? -1 : 1;
            int idx = static_cast<int>(p.data_bits) - 5;
            idx = (idx + delta + 4) % 4;
            p.data_bits = static_cast<uint8_t>(5 + idx);
        } else if (cursor == 3 && (k.left || k.right || k.enter || k.ch == ' ')) {
            const char order[3] = {'N', 'E', 'O'};
            int cur_i = (p.parity == 'E') ? 1 : ((p.parity == 'O') ? 2 : 0);
            int delta = k.left ? -1 : 1;
            p.parity = order[(cur_i + delta + 3) % 3];
        } else if (cursor == 4 && (k.left || k.right || k.enter || k.ch == ' ')) {
            p.stop_bits = (p.stop_bits == 2) ? 1 : 2;
        } else if (cursor == 5 && (k.left || k.right || k.enter || k.ch == ' ')) {
            int delta = k.left ? -1 : 1;
            p.tx_newline = static_cast<uint8_t>((p.tx_newline + delta + 3) % 3);
        } else if (cursor == 6 && (k.left || k.right || k.enter || k.ch == ' ')) {
            p.local_echo = !p.local_echo;
        }
        delay(25);
    }
}

void runProfileManagerScreen(SerialStoreConfig& cfg) {
    int cursor = cfg.active_idx;
    int scroll = 0;
    constexpr int kMaxVis = 5;
    if (cursor >= kMaxVis) scroll = cursor - kMaxVis + 1;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Serial Profiles");

        for (int i = 0; i < kMaxVis && (scroll + i) < static_cast<int>(cfg.profiles.size()); ++i) {
            int idx = scroll + i;
            int y = 26 + i * 18;
            bool sel = (idx == cursor);
            if (sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            std::string prefix = (idx == cfg.active_idx) ? "* " : "  ";
            cv.drawString(ui::fitCols(prefix + cfg.profiles[idx].name, 24).c_str(), 6, y + 2);

            cv.setTextDatum(top_right);
            if (!sel) cv.setTextColor(cfg::COL_CYAN, cfg::COL_BG);
            cv.drawString(usb_serial::formatParamsSummary(cfg.profiles[idx]).c_str(), 232, y + 2);
            cv.setTextDatum(top_left);
        }

        ui::drawHints("En:Use N:New E:Edit", "D:Del `:Back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;

        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up) {
            cursor = (cursor - 1 + static_cast<int>(cfg.profiles.size())) % static_cast<int>(cfg.profiles.size());
            if (cursor < scroll) scroll = cursor;
            if (cursor >= scroll + kMaxVis) scroll = std::max(0, static_cast<int>(cfg.profiles.size()) - kMaxVis);
        } else if (k.down) {
            cursor = (cursor + 1) % static_cast<int>(cfg.profiles.size());
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
            if (cursor < scroll) scroll = 0;
        } else if (k.enter) {
            cfg.active_idx = cursor;
            saveSerialConfig(cfg);
            ui::waitKeyRelease();
            return;
        } else if (lc == 'n') {
            if (cfg.profiles.size() >= kMaxProfiles) {
                ui::showToast("Profile Limit", "Max 16 profiles allowed", "", cfg::COL_YELLOW);
            } else {
                SerialProfile np;
                np.name = "Custom 9600 8N1";
                if (editProfileDialog(np, true)) {
                    cfg.profiles.push_back(np);
                    cursor = static_cast<int>(cfg.profiles.size()) - 1;
                    cfg.active_idx = cursor;
                    saveSerialConfig(cfg);
                    if (cursor >= kMaxVis) scroll = cursor - kMaxVis + 1;
                }
            }
            ui::waitKeyRelease();
        } else if (lc == 'e') {
            SerialProfile copy = cfg.profiles[cursor];
            if (editProfileDialog(copy, false)) {
                cfg.profiles[cursor] = copy;
                saveSerialConfig(cfg);
            }
            ui::waitKeyRelease();
        } else if (lc == 'd') {
            if (cfg.profiles.size() <= 1) {
                ui::showToast("Cannot Delete", "Keep at least 1 profile", "", cfg::COL_YELLOW);
            } else if (ui::promptConfirm("Delete Profile?", cfg.profiles[cursor].name, "Remove from /serial.cfg?")) {
                cfg.profiles.erase(cfg.profiles.begin() + cursor);
                if (cfg.active_idx >= static_cast<int>(cfg.profiles.size())) {
                    cfg.active_idx = static_cast<int>(cfg.profiles.size()) - 1;
                } else if (cfg.active_idx > cursor) {
                    --cfg.active_idx;
                }
                if (cursor >= static_cast<int>(cfg.profiles.size())) {
                    cursor = static_cast<int>(cfg.profiles.size()) - 1;
                }
                if (cursor < scroll) scroll = cursor;
                saveSerialConfig(cfg);
            }
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

int runSerialOverlay(bool local_echo) {
    auto& cv = ui::canvas();
    std::string echo_item = std::string("Local Echo: ") + (local_echo ? "ON" : "OFF");
    const char* items[6] = {
        "Resume Terminal",
        "Send Break (250ms)",
        "Send Ctrl-C (^C)",
        "Send ESC",
        echo_item.c_str(),
        "Disconnect",
    };
    int sel = 0;
    ui::waitKeyRelease();

    while (true) {
        cv.fillRect(24, 16, 192, 108, cfg::COL_DARK);
        cv.drawRect(24, 16, 192, 108, cfg::COL_ORANGE);
        for (int i = 0; i < 6; ++i) {
            int y = 21 + i * 16;
            if (i == sel) {
                cv.fillRect(30, y - 1, 180, 14, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(i == 5 ? cfg::COL_RED : cfg::COL_CREAM, cfg::COL_DARK);
            }
            cv.drawString(items[i], 38, y + 2);
        }
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return 0;
        }
        if (k.up) sel = (sel + 5) % 6;
        if (k.down) sel = (sel + 1) % 6;
        if (k.enter) {
            ui::waitKeyRelease();
            return sel;
        }
        delay(25);
    }
}

void runSerialTerminalSession(SerialProfile profile, const UsbSerialDeviceInfo& info, bool want_log) {
    ui::waitKeyRelease();
    term_ui::term().reset();

    UsbSerialTransport transport;
    transport.setProfile(profile);
    if (!transport.begin()) {
        ui::showToast("Connect Failed", transport.lastError(), "", cfg::COL_RED);
        return;
    }

    SessionLogger logger;
    if (want_log) {
        std::string dev_info = info.chip_label + " " + usb_serial::formatVidPid(info.vid, info.pid);
        logger.startSerial(profile.name, dev_info, usb_serial::formatParamsSummary(profile));
    }

    uint8_t rx_buf[512];
    int last_bat_pct = ui::readBatteryPct();
    std::string last_clk_hm = time_sync::formatClockHm();
    uint32_t brk_until_ms = 0;
    std::string params_tag = usb_serial::formatParamsSummary(profile);
    bool need_redraw = true;

    while (true) {
        app_alarm::checkBackground();
        usb_serial::poll();

        if (!transport.connected()) {
            std::string saved_log = logger.active() ? logger.path() : "";
            logger.stop();
            transport.end();
            ui::showToast("USB Disconnected", "USB device disconnected",
                          saved_log.empty() ? "" : ("Log: " + saved_log), cfg::COL_YELLOW);
            return;
        }

        size_t rn = transport.read(rx_buf, sizeof(rx_buf));
        if (rn > 0) {
            term_ui::term().feed(reinterpret_cast<const char*>(rx_buf), rn);
            if (logger.active()) {
                logger.appendRaw(rx_buf, rn);
            }
            need_redraw = true;
        }
        logger.pollFlush();

        uint32_t now_ms = millis();
        if (brk_until_ms != 0 && static_cast<int32_t>(now_ms - brk_until_ms) >= 0) {
            brk_until_ms = 0;
            need_redraw = true;
        }

        int cur_bat_pct = ui::readBatteryPct();
        if (cur_bat_pct != last_bat_pct) {
            last_bat_pct = cur_bat_pct;
            need_redraw = true;
        }
        std::string cur_clk_hm = time_sync::formatClockHm();
        if (cur_clk_hm != last_clk_hm) {
            last_clk_hm = cur_clk_hm;
            need_redraw = true;
        }

        KeyInput k = ui::pollInput(90, false);
        if (k.btn_g0 || k.esc) {
            int action = runSerialOverlay(profile.local_echo);
            if (action == 1) {
                if (transport.sendBreak(250)) {
                    brk_until_ms = millis() + 1500;
                }
            } else if (action == 2) {
                term_ui::term().resetScrollView();
                const uint8_t ctrl_c = 0x03;
                transport.write(&ctrl_c, 1);
            } else if (action == 3) {
                term_ui::term().resetScrollView();
                const uint8_t esc = 0x1B;
                transport.write(&esc, 1);
            } else if (action == 4) {
                profile.local_echo = !profile.local_echo;
            } else if (action == 5) {
                std::string saved_log = logger.active() ? logger.path() : "";
                logger.stop();
                transport.end();
                if (!saved_log.empty()) {
                    ui::showToast("Log Saved", saved_log, "", cfg::COL_GREEN);
                }
                return;
            }
            need_redraw = true;
        } else if (k.fn && (k.ch == 'b' || k.ch == 'B')) {
            if (transport.sendBreak(250)) {
                brk_until_ms = millis() + 1500;
                need_redraw = true;
            }
        } else if (k.opt) {
            // Opt 键保留用于本地终端 120 行历史翻页，不发送到串口设备
            if (k.ch == ';' || k.ch == ':' || k.up) {
                term_ui::term().scrollViewUp(7);
                need_redraw = true;
            } else if (k.ch == '.' || k.ch == '>' || k.down) {
                term_ui::term().scrollViewDown(7);
                need_redraw = true;
            }
        } else {
            uint8_t seq[4];
            size_t slen = term_ui::encodeKey(k, seq, profile.tx_newline, false);
            if (slen > 0) {
                if (term_ui::term().viewOffset() > 0) {
                    term_ui::term().resetScrollView();
                    need_redraw = true;
                }
                transport.write(seq, slen);
                if (profile.local_echo) {
                    if (k.enter && profile.tx_newline == 0) {
                        term_ui::term().feed("\r\n", 2);
                    } else {
                        term_ui::term().feed(reinterpret_cast<const char*>(seq), slen);
                    }
                    need_redraw = true;
                }
            }
        }

        if (need_redraw) {
            const char* st_tag = (brk_until_ms != 0) ? "BRK" : params_tag.c_str();
            uint16_t st_col = (brk_until_ms != 0) ? cfg::COL_YELLOW : cfg::COL_CYAN;
            const char* log_tag = logger.active() ? "LOG" : ((want_log && logger.failed()) ? "NOSD" : nullptr);
            uint16_t log_col = logger.active() ? cfg::COL_GREEN : cfg::COL_RED;
            term_ui::render(profile.name, st_tag, st_col, log_tag, log_col);
            need_redraw = false;
        }
        delay(10);
    }
}

}  // namespace

void runSerialConsoleApp() {
    SerialStoreConfig cfg = loadSerialConfig();
    ui::waitKeyRelease();

    while (true) {
        usb_serial::poll();
        UsbSerialDeviceInfo info = usb_serial::deviceInfo();
        const SerialProfile& active = cfg.profiles[cfg.active_idx];

        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Serial Console");

        cv.setTextDatum(top_left);
        if (!info.host_started) {
            cv.setTextColor(cfg::COL_RED, cfg::COL_BG);
            cv.drawString("USB Host init failed!", 8, 28);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Reboot back to Normal mode", 8, 43);
        } else if (info.attached) {
            std::string dev_line = "Ready: [" + info.chip_label + "] " +
                                   usb_serial::formatVidPid(info.vid, info.pid);
            cv.setTextColor(cfg::COL_GREEN, cfg::COL_BG);
            cv.drawString(ui::fitCols(dev_line, 37).c_str(), 8, 28);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Press Enter to open console", 8, 43);
        } else if (info.unsupported_attached) {
            std::string unsup_line = "Unsupported: " + usb_serial::formatVidPid(info.vid, info.pid) +
                                     " (" + info.chip_label + ")";
            cv.setTextColor(cfg::COL_RED, cfg::COL_BG);
            cv.drawString(ui::fitCols(unsup_line, 37).c_str(), 8, 28);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Supports FTDI/CP210x/CH34x/CDC", 8, 43);
        } else if (info.hub_attached) {
            cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
            cv.drawString("USB Hub detected - plug adapter", 8, 28);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Waiting for USB serial device...", 8, 43);
        } else {
            cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
            cv.drawString("Waiting for USB serial device...", 8, 28);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("Powered hub/5V VBUS may be needed", 8, 43);
        }

        cv.drawFastHLine(6, 58, 228, cfg::COL_DIM);

        std::string prof_line = "Profile: " + active.name;
        cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
        cv.drawString(ui::fitCols(prof_line, 37).c_str(), 8, 64);

        std::string param_line = usb_serial::formatParamsSummary(active) +
                                 "  NL:" + newlineLabel(active.tx_newline) +
                                 "  Echo:" + (active.local_echo ? "ON" : "OFF");
        cv.setTextColor(cfg::COL_CYAN, cfg::COL_BG);
        cv.drawString(ui::fitCols(param_line, 37).c_str(), 8, 79);

        cv.setTextColor(cfg.log_enabled ? cfg::COL_GREEN : cfg::COL_GRAY, cfg::COL_BG);
        cv.drawString(cfg.log_enabled ? "SD Log: ON (/serial/logs)" : "SD Log: OFF", 8, 97);

        ui::drawHints("En:Conn P:Prof L:Log", "` / G0:Exit");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;

        if (k.esc || k.btn_g0) {
            if (ui::promptConfirm("Exit USB Host Mode?", "Reboot back to Normal mode",
                                  "Restores USB Keyboard & upload")) {
                return;
            }
            ui::waitKeyRelease();
        } else if (k.enter) {
            if (!info.attached) {
                ui::showToast("No Serial Device", "Connect FTDI/CP210x/CH34x/CDC",
                              "Use powered hub if bus-powered", cfg::COL_YELLOW);
            } else {
                runSerialTerminalSession(active, info, cfg.log_enabled);
            }
            ui::waitKeyRelease();
        } else if (lc == 'p') {
            runProfileManagerScreen(cfg);
            ui::waitKeyRelease();
        } else if (lc == 'l') {
            cfg.log_enabled = !cfg.log_enabled;
            saveSerialConfig(cfg);
            ui::waitKeyRelease();
        }
        delay(25);
    }
}
