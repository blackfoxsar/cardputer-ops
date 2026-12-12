#include "ui_shell.h"

#include <M5Cardputer.h>
#include <WiFi.h>
#include <driver/gpio.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

#include "app_alarm.h"
#include "app_db_meter.h"
#include "app_editor.h"
#include "app_keyboard.h"
#include "app_music.h"
#include "app_net_tools.h"
#include "app_recorder.h"
#include "app_sd_format.h"
#include "app_serial.h"
#include "app_snake.h"
#include "app_sudoku.h"
#include "app_time.h"
#include "app_totp.h"
#include "app_wifi.h"
#include "config.h"
#include "csv_codec.h"
#include "session_logger.h"
#include "ssh_engine.h"
#include "ssh_policy.h"
#include "storage.h"
#include "term_ui.h"
#include "time_sync.h"
#include "ui_common.h"
#include "usb_role.h"

namespace {

SshEngine g_ssh;

// ── SSH Keys Screen ───────────────────────────────────────────────────

struct KeyGenMenuOption {
    const char* menu_label;
    SshKeyKind kind;
    const char* default_name;
    const char* eta_hint;
    bool is_legacy;
};

struct KeyGenProgressCtx {
    std::string name;
    const char* eta_hint;
};

void drawKeyGenProgress(uint32_t elapsed_sec, void* user_ctx) {
    auto* pctx = static_cast<KeyGenProgressCtx*>(user_ctx);
    auto& cv = ui::canvas();
    cv.fillScreen(cfg::COL_BG);
    ui::drawHeader("Generating Key...");
    cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
    cv.drawString(ui::fitCols(pctx->name, 36).c_str(), 12, 40);
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString(pctx->eta_hint, 12, 58);
    cv.setTextColor(cfg::COL_CYAN, cfg::COL_BG);
    std::string el = "Elapsed: " + std::to_string(elapsed_sec) + "s";
    cv.drawString(el.c_str(), 12, 78);
    ui::drawHints("Working...");
    cv.pushSprite(0, 0);
}

struct KeyDisplayEntry {
    std::string name;
    std::string algo_label;
    bool is_legacy = false;
};

std::vector<KeyDisplayEntry> loadKeyDisplayEntries() {
    auto names = storage::listKeys(false);
    std::vector<KeyDisplayEntry> out;
    out.reserve(names.size());
    for (const auto& name : names) {
        auto info = SshEngine::inspectStoredKey(name);
        out.push_back(KeyDisplayEntry{name, info.label, info.is_legacy});
    }
    return out;
}

void drawKeyListRow(M5Canvas& cv, int y, bool sel, const KeyDisplayEntry& entry) {
    if (sel) {
        cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
        cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
    } else {
        cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
    }

    size_t label_len = entry.algo_label.size();
    size_t max_name = (label_len + 2 < 36) ? (36 - label_len - 1) : 12;
    cv.drawString(ui::fitCols(entry.name, max_name).c_str(), 8, y + 2);

    if (!sel) {
        uint16_t tag_col = entry.is_legacy ? cfg::COL_YELLOW : cfg::COL_CYAN;
        cv.setTextColor(tag_col, cfg::COL_BG);
    }
    cv.setTextDatum(top_right);
    cv.drawString(entry.algo_label.c_str(), 232, y + 2);
    cv.setTextDatum(top_left);
}

void runKeyGenDialog() {
    static const KeyGenMenuOption kOpts[] = {
        {"Ed25519 (recommended)", SshKeyKind::ED25519,    "id_ed25519",  "Fast (<1s)",              false},
        {"ECDSA P-384 (NSA)",     SshKeyKind::ECDSA_P384, "id_ecdsa384", "Fast (<1s)",              false},
        {"RSA 3072 (rsa-sha2)",   SshKeyKind::RSA_3072,   "id_rsa3072",  "RSA-3072: ~10-40s",       false},
        {"RSA 4096 (rsa-sha2)",   SshKeyKind::RSA_4096,   "id_rsa4096",  "RSA-4096: ~30-120s",      false},
        {"ECDSA P-256 [Legacy]",  SshKeyKind::ECDSA_P256, "id_ecdsa256", "Fast (<1s) [Legacy]",     true},
        {"RSA 2048 [Legacy]",     SshKeyKind::RSA_2048,   "id_rsa2048",  "RSA-2048: 5-15s [Legacy]", true},
    };
    constexpr int kCount = static_cast<int>(sizeof(kOpts) / sizeof(kOpts[0]));
    constexpr int kMaxVis = 5;
    int sel = 0;
    int scroll = 0;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Generate SSH Key");
        for (int i = 0; i < kMaxVis && (scroll + i) < kCount; ++i) {
            int idx = scroll + i;
            int y = 26 + i * 18;
            if (idx == sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(kOpts[idx].is_legacy ? cfg::COL_YELLOW : cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(ui::fitCols(kOpts[idx].menu_label, 36).c_str(), 8, y + 2);
        }
        ui::drawHints("Enter choose", "` / G0 cancel");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up) {
            sel = (sel - 1 + kCount) % kCount;
            if (sel < scroll) scroll = sel;
            if (sel >= scroll + kMaxVis) scroll = std::max(0, kCount - kMaxVis);
        } else if (k.down) {
            sel = (sel + 1) % kCount;
            if (sel >= scroll + kMaxVis) scroll = sel - kMaxVis + 1;
            if (sel < scroll) scroll = 0;
        } else if (k.enter) {
            std::string name = kOpts[sel].default_name;
            if (!ui::promptText("Key Filename", "Saved in /keys/<name>", name, false, 32) || name.empty()) {
                return;
            }
            KeyGenProgressCtx pctx{name, kOpts[sel].eta_hint};
            drawKeyGenProgress(0, &pctx);

            KeyGenResult res = SshEngine::generateKeyPair(
                kOpts[sel].kind, name, drawKeyGenProgress, &pctx);
            if (res.ok) {
                ui::showToast("Key Generated", "/keys/" + res.priv_name, "View key -> E export SD", cfg::COL_GREEN);
            } else {
                ui::showToast("KeyGen Failed", res.error, "", cfg::COL_RED);
            }
            return;
        }
        delay(25);
    }
}

void runKeyExportDialog(const std::string& priv_name, bool has_pub) {
    KeySdResult res;
    if (!has_pub) {
        if (!ui::promptConfirm("Export Key to SD?", priv_name, "Save to /sd/ssh/keys/")) {
            return;
        }
        res = storage::exportKeyToSD(priv_name, true, false);
    } else {
        const char* opts[2] = {
            "1. Private + .pub (pair)",
            "2. Public key (.pub) only",
        };
        int sel = 0;
        bool chosen = false;
        bool export_priv = true;
        bool export_pub = true;
        ui::waitKeyRelease();

        while (!chosen) {
            auto& cv = ui::canvas();
            cv.fillScreen(cfg::COL_BG);
            ui::drawHeader("Export Key to SD");

            for (int i = 0; i < 2; ++i) {
                int y = 28 + i * 20;
                if (i == sel) {
                    cv.fillRect(6, y - 2, 228, 17, cfg::COL_ORANGE);
                    cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
                } else {
                    cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
                }
                cv.drawString(opts[i], 12, y + 2);
            }

            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString(ui::fitCols("/sd/ssh/keys/" + priv_name, 37).c_str(), 10, 76);
            ui::drawHints("Enter / 1-2 export", "` cancel");
            cv.pushSprite(0, 0);

            KeyInput k = ui::pollInput();
            ui::applyMenuNav(k);
            if (k.esc || k.btn_g0) {
                ui::waitKeyRelease();
                return;
            }
            if (k.up || k.down) sel = 1 - sel;
            else if (k.ch == '1') {
                export_priv = true;
                export_pub = true;
                chosen = true;
            } else if (k.ch == '2') {
                export_priv = false;
                export_pub = true;
                chosen = true;
            } else if (k.enter) {
                export_priv = (sel == 0);
                export_pub = true;
                chosen = true;
            }
            delay(25);
        }
        res = storage::exportKeyToSD(priv_name, export_priv, export_pub);
    }

    if (!res.sd_ok) {
        ui::showToast("SD Error", res.error, "Insert FAT32 microSD card", cfg::COL_RED);
    } else if (res.ok) {
        const char* desc = (res.did_priv && res.did_pub)
                               ? "Private + .pub saved"
                               : (res.did_pub ? ".pub saved" : "Private key saved");
        ui::showToast("Exported to SD", "/sd/ssh/keys/" + priv_name, desc, cfg::COL_GREEN);
    } else {
        ui::showToast("Export Failed", res.error, "", cfg::COL_RED);
    }
}

void runKeyDetailScreen(const std::string& priv_name) {
    std::string priv;
    std::string pub;
    storage::readKeyFile(priv_name, priv);
    bool has_pub = storage::readKeyFile(priv_name + ".pub", pub);
    while (!pub.empty() && (pub.back() == '\n' || pub.back() == '\r')) {
        pub.pop_back();
    }
    auto key_info = SshEngine::inspectStoredKey(priv_name);
    size_t priv_bytes = priv.size();
    ssh_policy::secureClearString(priv);

    std::vector<std::string> lines;
    if (has_pub && !pub.empty()) {
        for (size_t pos = 0; pos < pub.size(); pos += 37) {
            lines.push_back(pub.substr(pos, 37));
        }
    }

    constexpr size_t kMaxVis = 4;
    size_t scroll = 0;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader(priv_name.c_str());

        cv.setTextColor(key_info.is_legacy ? cfg::COL_YELLOW : cfg::COL_CYAN, cfg::COL_BG);
        std::string type_line = "Type: " + key_info.label + (key_info.is_legacy ? " [LEGACY]" : "");
        cv.drawString(ui::fitCols(type_line, 27).c_str(), 8, 25);

        cv.setTextDatum(top_right);
        cv.setTextColor(has_pub ? cfg::COL_GREEN : cfg::COL_YELLOW, cfg::COL_BG);
        cv.drawString(has_pub ? "PRIV+PUB" : "PRIV", 232, 25);
        cv.setTextDatum(top_left);

        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        std::string info = "Priv: " + std::to_string(priv_bytes) + " B   " +
                           (has_pub ? ("Pub: " + std::to_string(pub.size()) + " B") : "Pub: none");
        cv.drawString(ui::fitCols(info, 37).c_str(), 8, 39);

        if (lines.empty()) {
            cv.setTextColor(cfg::COL_YELLOW, cfg::COL_BG);
            cv.drawString("No .pub sidecar found", 8, 56);
        } else {
            for (size_t i = 0; i < kMaxVis && (scroll + i) < lines.size(); ++i) {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
                cv.drawString(lines[scroll + i].c_str(), 8, 55 + static_cast<int>(i) * 14);
            }
        }

        bool scrollable = (lines.size() > kMaxVis);
        ui::drawHints("E export SD", scrollable ? ";. scroll  ` back" : "` / G0 back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (lc == 'e') {
            runKeyExportDialog(priv_name, has_pub);
            ui::waitKeyRelease();
        } else if (k.up && scroll > 0) {
            --scroll;
        } else if (k.down && scrollable && (scroll + kMaxVis) < lines.size()) {
            ++scroll;
        }
        delay(25);
    }
}

void runKeyImportSdScreen() {
    bool sd_ok = false;
    std::string err;
    auto sd_keys = storage::listSdKeys(sd_ok, err);
    if (!sd_ok) {
        ui::showToast("SD Error", err, "Insert FAT32 microSD card", cfg::COL_RED);
        return;
    }
    if (sd_keys.empty()) {
        ui::showToast("No Keys on SD", "Put keys in /sd/ssh/keys/", "", cfg::COL_YELLOW);
        return;
    }

    std::vector<std::string> opts;
    bool has_all = (sd_keys.size() > 1);
    if (has_all) {
        opts.push_back("[ Import ALL (" + std::to_string(sd_keys.size()) + ") ]");
    }
    for (const auto& name : sd_keys) {
        opts.push_back(name);
    }

    int cursor = 0;
    int scroll = 0;
    constexpr int kMaxVis = 5;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Import Key (SD)");

        for (int i = 0; i < kMaxVis && (scroll + i) < static_cast<int>(opts.size()); ++i) {
            int idx = scroll + i;
            int y = 26 + i * 18;
            bool sel = (idx == cursor);
            if (sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor((has_all && idx == 0) ? cfg::COL_GREEN : cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(ui::fitCols(opts[idx], 34).c_str(), 10, y + 2);
        }

        ui::drawHints("Enter import", "` back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up) {
            cursor = (cursor - 1 + static_cast<int>(opts.size())) % static_cast<int>(opts.size());
            if (cursor < scroll) scroll = cursor;
            if (cursor >= scroll + kMaxVis) scroll = std::max(0, static_cast<int>(opts.size()) - kMaxVis);
        } else if (k.down) {
            cursor = (cursor + 1) % static_cast<int>(opts.size());
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
            if (cursor < scroll) scroll = 0;
        } else if (k.enter) {
            if (has_all && cursor == 0) {
                int ok_cnt = 0;
                for (const auto& name : sd_keys) {
                    if (storage::importKeyFromSD(name).ok) {
                        ++ok_cnt;
                    }
                }
                ui::showToast("Import Complete",
                              "Imported " + std::to_string(ok_cnt) + "/" + std::to_string(sd_keys.size()) + " keys",
                              "/keys/", ok_cnt > 0 ? cfg::COL_GREEN : cfg::COL_RED);
                return;
            }
            const std::string& key_name = opts[cursor];
            auto existing = storage::listKeys(false);
            if (std::find(existing.begin(), existing.end(), key_name) != existing.end()) {
                if (!ui::promptConfirm("Overwrite Key?", key_name, "Replace existing in /keys/?")) {
                    ui::waitKeyRelease();
                    continue;
                }
            }
            auto res = storage::importKeyFromSD(key_name);
            if (!res.sd_ok) {
                ui::showToast("SD Error", res.error, "Insert FAT32 microSD card", cfg::COL_RED);
            } else if (res.ok) {
                ui::showToast("Key Imported", "/keys/" + key_name,
                              res.did_pub ? "Private + .pub imported" : "Private key imported",
                              cfg::COL_GREEN);
            } else {
                ui::showToast("Import Failed", res.error, "", cfg::COL_RED);
            }
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

void runKeysScreen() {
    auto keys = loadKeyDisplayEntries();
    int cursor = 0;
    int scroll = 0;
    constexpr int kMaxVis = 5;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("SSH Keys (/keys)");
        if (keys.empty()) {
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("No private keys stored", 44, 48);
            cv.drawString("G gen  or  I import from SD", 34, 66);
        } else {
            for (int i = 0; i < kMaxVis && (scroll + i) < static_cast<int>(keys.size()); ++i) {
                int idx = scroll + i;
                int y = 26 + i * 18;
                drawKeyListRow(cv, y, idx == cursor, keys[idx]);
            }
        }
        ui::drawHints("G:Gen I:SD Enter", "D:Del `:Back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (lc == 'g') {
            runKeyGenDialog();
            keys = loadKeyDisplayEntries();
            cursor = scroll = 0;
            ui::waitKeyRelease();
        } else if (lc == 'i') {
            runKeyImportSdScreen();
            keys = loadKeyDisplayEntries();
            if (cursor >= static_cast<int>(keys.size())) {
                cursor = keys.empty() ? 0 : static_cast<int>(keys.size()) - 1;
            }
            if (cursor < scroll) scroll = cursor;
            ui::waitKeyRelease();
        } else if (k.up && !keys.empty()) {
            cursor = (cursor - 1 + static_cast<int>(keys.size())) % static_cast<int>(keys.size());
            if (cursor < scroll) scroll = cursor;
            if (cursor >= scroll + kMaxVis) scroll = std::max(0, static_cast<int>(keys.size()) - kMaxVis);
        } else if (k.down && !keys.empty()) {
            cursor = (cursor + 1) % static_cast<int>(keys.size());
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
            if (cursor < scroll) scroll = 0;
        } else if (lc == 'd' && !keys.empty()) {
            if (ui::promptConfirm("Delete Key?", keys[cursor].name, "Deletes private & .pub")) {
                storage::deleteKeyPair(keys[cursor].name);
                keys = loadKeyDisplayEntries();
                if (cursor >= static_cast<int>(keys.size()) && cursor > 0) --cursor;
                if (cursor < scroll) scroll = cursor;
            }
            ui::waitKeyRelease();
        } else if (k.enter && !keys.empty()) {
            runKeyDetailScreen(keys[cursor].name);
            keys = loadKeyDisplayEntries();
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

// ── Host Editor & Picker ──────────────────────────────────────────────

std::string pickKeyDialog(const std::string& current) {
    auto keys = loadKeyDisplayEntries();
    int total = static_cast<int>(keys.size()) + 1;

    int sel = 0;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i].name == current) {
            sel = static_cast<int>(i) + 1;
            break;
        }
    }

    int scroll = 0;
    constexpr int kMaxVis = 5;
    if (sel >= kMaxVis) {
        scroll = sel - kMaxVis + 1;
    }
    ui::waitKeyRelease();
    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Select SSH Key");
        for (int i = 0; i < kMaxVis && (scroll + i) < total; ++i) {
            int idx = scroll + i;
            int y = 26 + i * 18;
            bool is_sel = (idx == sel);
            if (idx == 0) {
                if (is_sel) {
                    cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                    cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
                } else {
                    cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
                }
                cv.drawString("(none - password auth)", 8, y + 2);
            } else {
                drawKeyListRow(cv, y, is_sel, keys[idx - 1]);
            }
        }
        ui::drawHints("Enter select", "` cancel");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return current;
        }
        if (k.up) {
            sel = (sel - 1 + total) % total;
            if (sel < scroll) scroll = sel;
            if (sel >= scroll + kMaxVis) scroll = std::max(0, total - kMaxVis);
        } else if (k.down) {
            sel = (sel + 1) % total;
            if (sel >= scroll + kMaxVis) scroll = sel - kMaxVis + 1;
            if (sel < scroll) scroll = 0;
        } else if (k.enter) {
            return sel == 0 ? "" : keys[sel - 1].name;
        }
        delay(25);
    }
}

void editLegacyAlgosDialog(uint32_t& mask) {
    const auto* opts = ssh_legacy::options();
    int count = static_cast<int>(ssh_legacy::optionCount());
    int cursor = 0;
    int scroll = 0;
    constexpr int kMaxVis = 5;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        std::string hdr = "Legacy Algos (" + std::to_string(ssh_legacy::countEnabled(mask)) +
                          "/" + std::to_string(count) + ")";
        ui::drawHeader(hdr.c_str());

        for (int i = 0; i < kMaxVis && (scroll + i) < count; ++i) {
            int idx = scroll + i;
            int y = 26 + i * 18;
            bool sel = (idx == cursor);
            bool on = (mask & opts[idx].bit) != 0;
            if (sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(on ? cfg::COL_YELLOW : cfg::COL_CREAM, cfg::COL_BG);
            }
            std::string row = std::string(on ? "[X] " : "[ ] ") + opts[idx].label;
            cv.drawString(ui::fitCols(row, 36).c_str(), 8, y + 2);
        }
        ui::drawHints("Enter/Spc toggle", "C:Clr  `:Back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up) {
            cursor = (cursor - 1 + count) % count;
            if (cursor < scroll) scroll = cursor;
            if (cursor >= scroll + kMaxVis) scroll = std::max(0, count - kMaxVis);
        } else if (k.down) {
            cursor = (cursor + 1) % count;
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
            if (cursor < scroll) scroll = 0;
        } else if (k.enter || k.ch == ' ') {
            mask ^= opts[cursor].bit;
        } else if (lc == 'c') {
            mask = 0;
        }
        delay(25);
    }
}

bool editHostForm(HostProfile& p, bool is_new) {
    if (is_new) {
        p.legacy = storage::loadDefaultLegacy();
        p.legacy_algos = 0;
    }

    enum FieldId {
        FIELD_HOST = 0,
        FIELD_USER,
        FIELD_PASS,
        FIELD_PORT,
        FIELD_KEY,
        FIELD_LEGACY,
        FIELD_LEGACY_ALGOS,
        FIELD_ALIAS,
        FIELD_SAVE,
    };

    int cursor = 0;
    int scroll = 0;
    constexpr int kMaxVis = 5;
    ui::waitKeyRelease();

    while (true) {
        std::vector<FieldId> fields = {
            FIELD_HOST, FIELD_USER, FIELD_PASS, FIELD_PORT, FIELD_KEY, FIELD_LEGACY
        };
        if (p.legacy) {
            fields.push_back(FIELD_LEGACY_ALGOS);
        }
        fields.push_back(FIELD_ALIAS);
        fields.push_back(FIELD_SAVE);

        int nfields = static_cast<int>(fields.size());
        if (cursor >= nfields) cursor = nfields - 1;
        if (cursor < scroll) scroll = cursor;
        if (cursor >= scroll + kMaxVis) scroll = std::max(0, cursor - kMaxVis + 1);
        if (scroll + kMaxVis > nfields) scroll = std::max(0, nfields - kMaxVis);

        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader(is_new ? "New SSH Host" : "Edit SSH Host");

        for (int i = 0; i < kMaxVis && (scroll + i) < nfields; ++i) {
            int idx = scroll + i;
            FieldId fid = fields[idx];
            int y = 26 + i * 18;
            bool sel = (idx == cursor);
            std::string row;
            uint16_t fg = cfg::COL_CREAM;

            switch (fid) {
            case FIELD_HOST:
                row = "Host: " + p.host;
                break;
            case FIELD_USER:
                row = "User: " + p.user;
                break;
            case FIELD_PASS:
                row = "Password: " +
                      (p.password.empty() ? std::string("(prompt)")
                                          : std::string(std::min<size_t>(p.password.size(), 10), '*'));
                break;
            case FIELD_PORT:
                row = "Port: " + std::to_string(p.port);
                break;
            case FIELD_KEY:
                row = "SSH Key: " + (p.key_file.empty() ? std::string("(none)") : p.key_file);
                break;
            case FIELD_LEGACY:
                row = std::string("Legacy SSH: ") +
                      (p.legacy ? "[X] Enabled (custom)" : "[ ] Modern (strict)");
                if (p.legacy) fg = cfg::COL_YELLOW;
                break;
            case FIELD_LEGACY_ALGOS:
                row = "  Legacy Algos: " + ssh_legacy::summarizeMask(p.legacy_algos);
                fg = (p.legacy_algos == 0) ? cfg::COL_YELLOW : cfg::COL_CYAN;
                break;
            case FIELD_ALIAS:
                row = "Alias: " + p.name;
                break;
            case FIELD_SAVE:
                row = "[ Save Host ]";
                fg = cfg::COL_GREEN;
                break;
            }

            if (sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(fg, cfg::COL_BG);
            }
            cv.drawString(ui::fitCols(row, 37).c_str(), 8, y + 2);
        }

        ui::drawHints("Enter edit/toggle", "S save  ` cancel");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;

        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return false;
        }
        if (k.up) {
            cursor = (cursor - 1 + nfields) % nfields;
            if (cursor < scroll) scroll = cursor;
            if (cursor >= scroll + kMaxVis) scroll = std::max(0, nfields - kMaxVis);
        } else if (k.down) {
            cursor = (cursor + 1) % nfields;
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
            if (cursor < scroll) scroll = 0;
        } else {
            FieldId cur_fid = fields[cursor];
            if (lc == 's' || (k.enter && cur_fid == FIELD_SAVE)) {
                if (p.host.empty() || p.user.empty()) {
                    ui::showToast("Missing Fields", "Host and User are required", "", cfg::COL_RED);
                    continue;
                }
                if (p.legacy && p.legacy_algos == 0) {
                    ui::showToast("Legacy SSH Empty",
                                  "Pick >=1 protocol in Legacy Algos",
                                  "or disable Legacy SSH",
                                  cfg::COL_YELLOW);
                    continue;
                }
                if (!p.legacy) {
                    p.legacy_algos = 0;
                }
                return true;
            } else if (k.enter || (k.ch == ' ' && cur_fid == FIELD_LEGACY)) {
                if (cur_fid == FIELD_HOST) ui::promptText("Host / IP", "e.g. 192.168.1.10", p.host, false, 63);
                else if (cur_fid == FIELD_USER) ui::promptText("Username", "e.g. root", p.user, false, 32);
                else if (cur_fid == FIELD_PASS) ui::promptText("Password", "Leave empty to prompt on connect", p.password, true, 63);
                else if (cur_fid == FIELD_PORT) {
                    std::string ps = std::to_string(p.port);
                    if (ui::promptText("SSH Port", "1 - 65535", ps, false, 5)) {
                        int v = std::atoi(ps.c_str());
                        if (v >= 1 && v <= 65535) p.port = static_cast<uint16_t>(v);
                    }
                } else if (cur_fid == FIELD_KEY) {
                    p.key_file = pickKeyDialog(p.key_file);
                } else if (cur_fid == FIELD_LEGACY) {
                    p.legacy = !p.legacy;
                } else if (cur_fid == FIELD_LEGACY_ALGOS) {
                    editLegacyAlgosDialog(p.legacy_algos);
                } else if (cur_fid == FIELD_ALIAS) {
                    ui::promptText("Alias (optional)", "Display name in host list", p.name, false, 32);
                }
            }
        }
        delay(25);
    }
}

// ── Active SSH Terminal Session ───────────────────────────────────────

int runSessionOverlay() {
    auto& cv = ui::canvas();
    const char* items[] = {
        "Resume Terminal",
        "Send Ctrl-C (^C)",
        "Send ESC",
        "Crypto Info",
        "Disconnect"
    };
    constexpr int kItems = 5;
    int sel = 0;
    ui::waitKeyRelease();
    while (true) {
        cv.fillRect(30, 18, 180, 102, cfg::COL_DARK);
        cv.drawRect(30, 18, 180, 102, cfg::COL_ORANGE);
        for (int i = 0; i < kItems; ++i) {
            int y = 25 + i * 18;
            if (i == sel) {
                cv.fillRect(36, y - 2, 168, 16, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(i == (kItems - 1) ? cfg::COL_RED : cfg::COL_CREAM, cfg::COL_DARK);
            }
            cv.drawString(items[i], 44, y + 2);
        }
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return 0;
        }
        if (k.up) sel = (sel + kItems - 1) % kItems;
        if (k.down) sel = (sel + 1) % kItems;
        if (k.enter) {
            ui::waitKeyRelease();
            return sel;
        }
        delay(25);
    }
}

void runSshSession(const HostProfile& profile) {
    if (WiFi.status() != WL_CONNECTED) {
        ui::showToast("WiFi Offline", "Open Wi-Fi to connect", "", cfg::COL_RED);
        return;
    }

    ui::waitKeyRelease();
    term_ui::term().reset();
    if (!g_ssh.startConnect(profile)) {
        ui::showToast("SSH Error", g_ssh.errorText(), "", cfg::COL_RED);
        return;
    }

    uint8_t rx_buf[512];
    int last_bat_pct = ui::readBatteryPct();
    std::string last_clk_hm = time_sync::formatClockHm();
    SessionLogger logger;
    bool want_log = storage::loadSettings().sd_log_enabled;
    bool log_started = false;

    while (true) {
        auto st = g_ssh.state();

        if (st == SshEngine::State::CONNECTING) {
            auto& cv = ui::canvas();
            cv.fillScreen(cfg::COL_BG);
            ui::drawHeader("SSH Connecting");
            cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            cv.drawString(ui::fitCols(profile.displayLabel(), 28).c_str(), 10, 42);
            cv.setTextDatum(top_right);
            cv.setTextColor(profile.legacy ? cfg::COL_YELLOW : cfg::COL_GREEN, cfg::COL_BG);
            cv.drawString(profile.legacy ? "LEGACY" : "MODERN", 230, 42);
            cv.setTextDatum(top_left);
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString(ui::fitCols(g_ssh.statusText(), 36).c_str(), 10, 62);
            ui::drawHints("` / G0 cancel");
            cv.pushSprite(0, 0);

            KeyInput k = ui::pollInput();
            if (k.esc || k.btn_g0) {
                g_ssh.disconnect();
                logger.stop();
                ui::waitKeyRelease();
                return;
            }
            delay(30);
            continue;
        }

        if (st == SshEngine::State::PROMPT_HOST_KEY) {
            auto info = g_ssh.hostPromptInfo();
            std::string l1 = (info.changed ? "KEY CHANGED: " : "New ") + info.key_type;
            std::string l2 = info.fingerprint;
            std::string l3 = l2.size() > 35 ? l2.substr(35) : "";
            bool ok = ui::promptConfirm(info.changed ? "WARNING: Host Changed" : "Trust Host Key?", l1, l2, l3);
            g_ssh.answerHostPrompt(ok);
            if (!ok) {
                g_ssh.disconnect();
                logger.stop();
                return;
            }
            continue;
        }

        if (st == SshEngine::State::PROMPT_INPUT) {
            auto info = g_ssh.inputPromptInfo();
            std::string val;
            bool ok = ui::promptText(info.title.c_str(), info.subtitle, val, info.masked, 63);
            g_ssh.answerInputPrompt(ok, val);
            if (!ok) {
                g_ssh.disconnect();
                logger.stop();
                return;
            }
            continue;
        }

        if (st == SshEngine::State::ERROR || st == SshEngine::State::DISCONNECTED) {
            std::string saved_log = logger.active() ? logger.path() : "";
            logger.stop();
            std::string err = g_ssh.errorText();
            ui::showToast(st == SshEngine::State::ERROR ? "SSH Error" : "Disconnected",
                          err.empty() ? g_ssh.statusText() : err,
                          saved_log.empty() ? "" : ("Log: " + saved_log),
                          st == SshEngine::State::ERROR ? cfg::COL_RED : cfg::COL_YELLOW);
            g_ssh.disconnect();
            return;
        }

        bool need_redraw = false;
        if (!log_started) {
            log_started = true;
            if (want_log) {
                logger.start(profile);
            }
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
        size_t rn = g_ssh.readRx(rx_buf, sizeof(rx_buf));
        if (rn > 0) {
            term_ui::term().feed(reinterpret_cast<const char*>(rx_buf), rn);
            if (logger.active()) {
                logger.appendRaw(rx_buf, rn);
            }
            need_redraw = true;
        }
        logger.pollFlush();

        KeyInput k = ui::pollInput(90, false);
        if (k.btn_g0) {
            int action = runSessionOverlay();
            if (action == 1) {
                term_ui::term().resetScrollView();
                const uint8_t ctrl_c = 0x03;
                g_ssh.writeTx(&ctrl_c, 1);
            } else if (action == 2) {
                term_ui::term().resetScrollView();
                const uint8_t esc = 0x1B;
                g_ssh.writeTx(&esc, 1);
            } else if (action == 3) {
                auto neg = g_ssh.negotiatedInfo();
                std::string l1 = "KEX: " + neg.kex + "\nHostKey: " + neg.hostkey;
                std::string l2 = "Cipher: " + neg.cipher + "\nMAC: " + neg.hmac;
                ui::showToast("SSH Crypto Info", l1, l2, cfg::COL_CYAN);
            } else if (action == 4) {
                std::string saved_log = logger.active() ? logger.path() : "";
                logger.stop();
                g_ssh.disconnect();
                if (!saved_log.empty()) {
                    ui::showToast("Log Saved", saved_log, "", cfg::COL_GREEN);
                }
                return;
            }
            need_redraw = true;
        } else if (k.opt) {
            // Opt key is reserved for local terminal scrollback paging (never transmitted over SSH).
            if (k.ch == ';' || k.ch == ':' || k.up) {
                term_ui::term().scrollViewUp(7);
                need_redraw = true;
            } else if (k.ch == '.' || k.ch == '>' || k.down) {
                term_ui::term().scrollViewDown(7);
                need_redraw = true;
            }
        } else {
            uint8_t seq[4];
            size_t slen = term_ui::encodeKey(k, seq, 0, true);
            if (slen > 0) {
                if (term_ui::term().viewOffset() > 0) {
                    term_ui::term().resetScrollView();
                    need_redraw = true;
                }
                g_ssh.writeTx(seq, slen);
            }
        }

        if (need_redraw) {
            const char* log_tag = logger.active() ? "LOG" : ((want_log && logger.failed()) ? "NOSD" : nullptr);
            uint16_t log_col = logger.active() ? cfg::COL_GREEN : cfg::COL_RED;
            std::string hdr = profile.displayLabel() + (profile.legacy ? "[L]" : "");
            term_ui::render(hdr, nullptr, cfg::COL_GREEN, log_tag, log_col);
        }
        delay(12);
    }
}

// ── Hosts, SD Sync, Settings & SSH Submenu ────────────────────────────

void runHostsScreen() {
    auto hosts = storage::loadHosts();
    int cursor = 0;
    int scroll = 0;
    constexpr int kMaxVis = 5;
    ui::waitKeyRelease();

    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("SSH Hosts");

        if (hosts.empty()) {
            cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
            cv.drawString("No saved hosts", 72, 48);
            cv.drawString("Press N to add or SD Import", 34, 66);
        } else {
            for (int i = 0; i < kMaxVis && (scroll + i) < static_cast<int>(hosts.size()); ++i) {
                int idx = scroll + i;
                int y = 26 + i * 18;
                bool sel = (idx == cursor);
                if (sel) {
                    cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
                    cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
                } else {
                    cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
                }
                cv.drawString(ui::fitCols(hosts[idx].displayLabel(), 26).c_str(), 8, y + 2);

                std::string badges;
                if (hosts[idx].legacy) badges += "[L]";
                if (!hosts[idx].key_file.empty()) badges += "[K]";
                else if (!hosts[idx].password.empty()) badges += "[P]";
                cv.setTextDatum(top_right);
                cv.drawString(badges.c_str(), 232, y + 2);
                cv.setTextDatum(top_left);
            }
        }
        ui::drawHints("Enter:Go N:New E:Edit", "D:Del `:Back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        char lc = k.ch ? static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch))) : 0;

        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up && !hosts.empty()) {
            cursor = (cursor - 1 + static_cast<int>(hosts.size())) % static_cast<int>(hosts.size());
            if (cursor < scroll) scroll = cursor;
        } else if (k.down && !hosts.empty()) {
            cursor = (cursor + 1) % static_cast<int>(hosts.size());
            if (cursor >= scroll + kMaxVis) scroll = cursor - kMaxVis + 1;
        } else if (lc == 'n') {
            HostProfile np;
            if (editHostForm(np, true)) {
                hosts.push_back(np);
                storage::saveHosts(hosts);
                cursor = static_cast<int>(hosts.size()) - 1;
                if (cursor >= kMaxVis) scroll = cursor - kMaxVis + 1;
            }
            ui::waitKeyRelease();
        } else if (lc == 'e' && !hosts.empty()) {
            HostProfile copy = hosts[cursor];
            if (editHostForm(copy, false)) {
                hosts[cursor] = copy;
                storage::saveHosts(hosts);
            }
            ui::waitKeyRelease();
        } else if (lc == 'd' && !hosts.empty()) {
            if (ui::promptConfirm("Delete Host?", hosts[cursor].displayLabel(), "Remove from /hosts.csv?")) {
                hosts.erase(hosts.begin() + cursor);
                storage::saveHosts(hosts);
                if (cursor >= static_cast<int>(hosts.size()) && cursor > 0) --cursor;
            }
            ui::waitKeyRelease();
        } else if (k.enter && !hosts.empty()) {
            runSshSession(hosts[cursor]);
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

void runSdSyncScreen() {
    int sel = 0;
    ui::waitKeyRelease();
    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("SD Import / Export");

        const char* opts[2] = {
            "Import from /sd/ssh/ -> Flash",
            "Export Flash -> /sd/ssh/"
        };
        for (int i = 0; i < 2; ++i) {
            int y = 30 + i * 22;
            if (i == sel) {
                cv.fillRect(6, y - 2, 228, 18, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(opts[i], 12, y + 2);
        }
        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        cv.drawString("CSV: hosts.csv, wifi.csv, keys/*", 12, 82);
        ui::drawHints("Enter run", "` back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up || k.down) sel = 1 - sel;
        if (k.enter) {
            SyncReport rep = (sel == 0) ? storage::importFromSD() : storage::exportToSD();
            if (!rep.sd_ok) {
                ui::showToast("SD Error", rep.error, "Insert FAT32 microSD card", cfg::COL_RED);
            } else {
                std::string summary = "Hosts: " + std::to_string(rep.hosts_count) +
                                      "  WiFi: " + std::to_string(rep.wifi_count) +
                                      "  Keys: " + std::to_string(rep.keys_count);
                ui::showToast(sel == 0 ? "Import Complete" : "Export Complete",
                              summary, "/sd/ssh/", cfg::COL_GREEN);
            }
        }
        delay(25);
    }
}

void runSettingsScreen() {
    int sel = 0;
    constexpr int kRows = 3;
    AppSettings st = storage::loadSettings();
    ui::waitKeyRelease();
    while (true) {
        FsStats fs = storage::getFsStats();
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("SSH Settings");

        std::string row0 = std::string("SD Session Log: ") + (st.sd_log_enabled ? "ON" : "OFF");
        std::string row1 = std::string("Default Legacy SSH: ") + (st.default_legacy ? "ON" : "OFF");
        const char* row2 = "Clear Known Hosts Cache";
        const char* rows[kRows] = {row0.c_str(), row1.c_str(), row2};

        for (int i = 0; i < kRows; ++i) {
            int y = 26 + i * 19;
            if (i == sel) {
                cv.fillRect(6, y - 2, 228, 17, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(ui::fitCols(rows[i], 36).c_str(), 10, y + 2);
        }

        cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
        std::string heap_s = "Heap free: " + std::to_string(ESP.getFreeHeap() / 1024) + " KB";
        std::string fs_s = "LittleFS: " + std::to_string(fs.used_bytes / 1024) + "/" +
                           std::to_string(fs.total_bytes / 1024) + " KB";
        cv.drawString(heap_s.c_str(), 10, 86);
        cv.drawString(fs_s.c_str(), 10, 101);
        ui::drawHints("Enter toggle/run", "` back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }
        if (k.up) {
            sel = (sel - 1 + kRows) % kRows;
        } else if (k.down) {
            sel = (sel + 1) % kRows;
        } else if (k.enter) {
            if (sel == 0) {
                st.sd_log_enabled = !st.sd_log_enabled;
                storage::saveSettings(st);
            } else if (sel == 1) {
                st.default_legacy = !st.default_legacy;
                storage::saveSettings(st);
            } else if (sel == 2 && ui::promptConfirm("Clear Known Hosts?", "Deletes /known_hosts.csv", "")) {
                storage::clearKnownHosts();
                ui::showToast("Cleared", "Known hosts reset", "", cfg::COL_GREEN);
                ui::waitKeyRelease();
            }
        }
        delay(25);
    }
}

void runToolsFolderApp() {
    int cursor = 0;
    constexpr int kToolCount = 6;
    const char* items[kToolCount] = {
        "1. Alarm",
        "2. dB Meter",
        "3. Text Editor",
        "4. Format SD Card",
        "5. TOTP",
        "6. Keyboard (USB/BLE)",
    };

    ui::waitKeyRelease();
    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Tools");

        for (int i = 0; i < kToolCount; ++i) {
            int y = 24 + i * 15;
            if (i == cursor) {
                cv.fillRect(4, y - 1, 232, 14, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(items[i], 10, y + 2);
        }
        ui::drawHints("Enter / 1-6 open", "` / G0 back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }

        int open_idx = -1;
        if (k.up) cursor = (cursor + kToolCount - 1) % kToolCount;
        else if (k.down) cursor = (cursor + 1) % kToolCount;
        else if (k.enter) open_idx = cursor;
        else if (k.ch >= '1' && k.ch <= '6') {
            cursor = k.ch - '1';
            open_idx = cursor;
        }

        if (open_idx == 0) {
            runAlarmApp();
            ui::waitKeyRelease();
        } else if (open_idx == 1) {
            runDbMeterApp();
            ui::waitKeyRelease();
        } else if (open_idx == 2) {
            runTextEditorApp();
            ui::waitKeyRelease();
        } else if (open_idx == 3) {
            runSdFormatApp();
            ui::waitKeyRelease();
        } else if (open_idx == 4) {
            runTotpApp();
            ui::waitKeyRelease();
        } else if (open_idx == 5) {
            runKeyboardApp();
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

void runSettingsFolderApp() {
    int cursor = 0;
    constexpr int kSetCount = 3;
    const char* items[kSetCount] = {
        "1. Wi-Fi",
        "2. Date & Time",
        "3. Bluetooth (BLE)",
    };

    ui::waitKeyRelease();
    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Settings");

        for (int i = 0; i < kSetCount; ++i) {
            int y = 30 + i * 22;
            if (i == cursor) {
                cv.fillRect(6, y - 2, 228, 18, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(items[i], 12, y + 2);
        }
        ui::drawHints("Enter / 1-3 open", "` / G0 back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }

        int open_idx = -1;
        if (k.up) cursor = (cursor + kSetCount - 1) % kSetCount;
        else if (k.down) cursor = (cursor + 1) % kSetCount;
        else if (k.enter) open_idx = cursor;
        else if (k.ch >= '1' && k.ch <= '3') {
            cursor = k.ch - '1';
            open_idx = cursor;
        }

        if (open_idx == 0) {
            runWifiScannerApp();
            ui::waitKeyRelease();
        } else if (open_idx == 1) {
            runDateTimeApp();
            ui::waitKeyRelease();
        } else if (open_idx == 2) {
            runBluetoothSettingsApp();
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

void runGamesFolderApp() {
    int cursor = 0;
    const char* items[2] = {
        "1. Snake",
        "2. Sudoku",
    };

    ui::waitKeyRelease();
    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Games");

        for (int i = 0; i < 2; ++i) {
            int y = 30 + i * 22;
            if (i == cursor) {
                cv.fillRect(6, y - 2, 228, 18, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(items[i], 12, y + 2);
        }
        ui::drawHints("Enter / 1-2 play", "` / G0 back");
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
        else if (k.ch >= '1' && k.ch <= '2') {
            cursor = k.ch - '1';
            open_idx = cursor;
        }

        if (open_idx == 0) {
            runSnakeApp();
            ui::waitKeyRelease();
        } else if (open_idx == 1) {
            runSudokuApp();
            ui::waitKeyRelease();
        }
        delay(25);
    }
}

void runSshClientApp() {
    int cursor = 0;
    const char* items[4] = {
        "1. Hosts (Quick Connect)",
        "2. SSH Keys (Gen / View)",
        "3. SD Import / Export (CSV)",
        "4. SSH Settings & Info",
    };

    ui::waitKeyRelease();
    while (true) {
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("SSH Client");

        for (int i = 0; i < 4; ++i) {
            int y = 28 + i * 20;
            if (i == cursor) {
                cv.fillRect(4, y - 2, 232, 17, cfg::COL_ORANGE);
                cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
            } else {
                cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            }
            cv.drawString(items[i], 10, y + 2);
        }
        ui::drawHints("Enter / 1-4 open", "` / G0 back");
        cv.pushSprite(0, 0);

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }

        int open_idx = -1;
        if (k.up) cursor = (cursor + 3) % 4;
        else if (k.down) cursor = (cursor + 1) % 4;
        else if (k.enter) open_idx = cursor;
        else if (k.ch >= '1' && k.ch <= '4') {
            cursor = k.ch - '1';
            open_idx = cursor;
        }

        if (open_idx == 0) {
            runHostsScreen();
            ui::waitKeyRelease();
        } else if (open_idx == 1) {
            runKeysScreen();
            ui::waitKeyRelease();
        } else if (open_idx == 2) {
            runSdSyncScreen();
            ui::waitKeyRelease();
        } else if (open_idx == 3) {
            runSettingsScreen();
            ui::waitKeyRelease();
        }

        delay(25);
    }
}

}  // namespace

void UiShell::begin() {
    auto m5cfg = M5.config();
    M5Cardputer.begin(m5cfg, true);
    // M5Unified drives GPIO46 output-HIGH during board detection and does not restore it
    // on Cardputer-Adv. GPIO46 is the ES8311 ADC data line (ASDOUT); leaving it driven
    // makes the microphone record silence, so release it back to its reset state.
    gpio_reset_pin(GPIO_NUM_46);
    // M5GFX >= 0.3.0 already sets rotation_offset=1 for Cardputer-Adv (rotation 0 is 240x135).
    // Only apply setRotation(1) if the panel initialized in portrait orientation.
    if (M5Cardputer.Display.width() < M5Cardputer.Display.height()) {
        M5Cardputer.Display.setRotation(1);
    }

    ui::initCanvas();
    storage::begin();
    app_alarm::init();
    time_sync::applyTimezone(storage::loadSettings().tz_offset_hours);

    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.mode(WIFI_OFF);
}

void UiShell::tick() {
    if (usb_role::isHostMode()) {
        runSerialConsoleApp();
        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Rebooting...");
        cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
        cv.drawString("Switching to USB Device mode", 10, 48);
        cv.pushSprite(0, 0);
        usb_role::rebootToRole(usb_role::Role::DEVICE);
    }

    app_alarm::checkBackground();

    static int cursor = 0;
    constexpr int kMenuItems = 8;
    const char* items[kMenuItems] = {
        "1.SSH Client",
        "2.Net Tools >",
        "3.Voice Rec",
        "4.Audio Play",
        "5.Tools >",
        "6.Games >",
        "7.Settings >",
        "8.USB Serial",
    };

    auto& cv = ui::canvas();
    cv.fillScreen(cfg::COL_BG);
    ui::drawHeader("Cardputer Ops", true);

    for (int i = 0; i < kMenuItems; ++i) {
        int col = i % 2;
        int row = i / 2;
        int x = (col == 0) ? 6 : 123;
        int y = 26 + row * 22;
        bool sel = (i == cursor);
        if (sel) {
            cv.fillRect(x, y, 111, 18, cfg::COL_ORANGE);
            cv.setTextColor(cfg::COL_BG, cfg::COL_ORANGE);
        } else {
            cv.fillRect(x, y, 111, 18, cfg::COL_DARK);
            cv.drawRect(x, y, 111, 18, cfg::COL_DIM);
            cv.setTextColor(cfg::COL_CREAM, cfg::COL_DARK);
        }
        cv.drawString(items[i], x + 6, y + 5);
    }
    ui::drawHints(";.,/ move  Enter open", "1-8 shortcut");
    cv.pushSprite(0, 0);

    KeyInput k = ui::pollInput();
    ui::applyMenuNav(k);

    int open_idx = -1;
    if (k.up) {
        cursor = (cursor + kMenuItems - 2) % kMenuItems;
    } else if (k.down) {
        cursor = (cursor + 2) % kMenuItems;
    } else if (k.left || k.right) {
        int col = cursor % 2;
        if (k.left && col == 1) --cursor;
        else if (k.right && col == 0 && cursor + 1 < kMenuItems) ++cursor;
    } else if (k.enter) {
        open_idx = cursor;
    } else if (k.ch >= '1' && k.ch <= '8') {
        cursor = k.ch - '1';
        open_idx = cursor;
    }

    if (open_idx == 0) {
        runSshClientApp();
        ui::waitKeyRelease();
    } else if (open_idx == 1) {
        runNetToolsMenu();
        ui::waitKeyRelease();
    } else if (open_idx == 2) {
        runRecorderApp();
        ui::waitKeyRelease();
    } else if (open_idx == 3) {
        runMusicApp();
        ui::waitKeyRelease();
    } else if (open_idx == 4) {
        runToolsFolderApp();
        ui::waitKeyRelease();
    } else if (open_idx == 5) {
        runGamesFolderApp();
        ui::waitKeyRelease();
    } else if (open_idx == 6) {
        runSettingsFolderApp();
        ui::waitKeyRelease();
    } else if (open_idx == 7) {
        if (ui::promptConfirm("Enter USB Host Mode?",
                              "Reboot for USB Serial Console",
                              "USB Keyboard pauses in Host mode",
                              "Ext 5V hub/VBUS may be needed")) {
            auto& rcv = ui::canvas();
            rcv.fillScreen(cfg::COL_BG);
            ui::drawHeader("Rebooting...");
            rcv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
            rcv.drawString("Switching to USB Host mode", 10, 48);
            rcv.pushSprite(0, 0);
            usb_role::rebootToRole(usb_role::Role::HOST);
        }
        ui::waitKeyRelease();
    }

    delay(25);
}
