#include "app_totp.h"

#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <string>
#include <vector>

#include "config.h"
#include "time_sync.h"
#include "totp_core.h"
#include "ui_common.h"

namespace {

constexpr size_t kMaxTotpEntries = 32;
constexpr size_t kMaxImportBytes = 4096;

struct SdTotpGuard {
    bool spi_started = false;
    bool mounted = false;

    bool mount() {
        SPI.begin(cfg::SD_SCK, cfg::SD_MISO, cfg::SD_MOSI, cfg::SD_CS);
        spi_started = true;
        mounted = SD.begin(cfg::SD_CS, SPI, 25000000);
        return mounted;
    }

    ~SdTotpGuard() {
        if (mounted) SD.end();
        if (spi_started) SPI.end();
    }
};

struct SdTxtCandidate {
    std::string raw_name;
    std::string full_path;
    std::string ascii_name;
    bool ascii_ok = false;
    std::string name_err;
};

std::string baseFilename(const std::string& path) {
    size_t slash = path.find_last_of('/');
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

bool endsWithTxtNoCase(const std::string& s) {
    if (s.size() <= 4) return false;
    size_t off = s.size() - 4;
    return std::tolower(static_cast<unsigned char>(s[off])) == '.' &&
           std::tolower(static_cast<unsigned char>(s[off + 1])) == 't' &&
           std::tolower(static_cast<unsigned char>(s[off + 2])) == 'x' &&
           std::tolower(static_cast<unsigned char>(s[off + 3])) == 't';
}

std::vector<totp_core::TotpEntry> loadEntries() {
    if (!LittleFS.exists(cfg::FILE_TOTP)) {
        return {};
    }
    File f = LittleFS.open(cfg::FILE_TOTP, "r");
    if (!f) {
        return {};
    }
    std::string raw;
    raw.reserve(static_cast<size_t>(f.size()));
    while (f.available()) {
        int c = f.read();
        if (c < 0) break;
        raw.push_back(static_cast<char>(c));
    }
    f.close();
    return totp_core::parseEntries(raw);
}

bool saveEntries(const std::vector<totp_core::TotpEntry>& entries) {
    File f = LittleFS.open(cfg::FILE_TOTP, "w");
    if (!f) {
        return false;
    }
    std::string data = totp_core::serializeEntries(entries);
    size_t written = f.write(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    f.close();
    return written == data.size();
}

bool readSdTextFile(const std::string& path, std::string& out_data, std::string& out_err) {
    File f = SD.open(path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) {
        if (f) f.close();
        out_err = "Cannot open file";
        return false;
    }
    size_t sz = static_cast<size_t>(f.size());
    if (sz == 0) {
        f.close();
        out_err = "Empty file";
        return false;
    }
    if (sz > kMaxImportBytes) {
        f.close();
        out_err = "File > 4 KB";
        return false;
    }
    out_data.clear();
    out_data.reserve(sz);
    while (f.available()) {
        int c = f.read();
        if (c < 0) break;
        out_data.push_back(static_cast<char>(c));
    }
    f.close();
    return true;
}

// Upsert by ASCII name. Returns: 1 = added, 2 = updated, 0 = limit reached.
int upsertEntry(std::vector<totp_core::TotpEntry>& entries, const totp_core::TotpEntry& item) {
    for (auto& existing : entries) {
        if (existing.name == item.name) {
            existing = item;
            return 2;
        }
    }
    if (entries.size() >= kMaxTotpEntries) {
        return 0;
    }
    entries.push_back(item);
    return 1;
}

std::vector<SdTxtCandidate> scanSdTotpDir() {
    std::vector<SdTxtCandidate> out;
    File dir = SD.open(cfg::SD_DIR_TOTP);
    if (!dir || !dir.isDirectory()) {
        if (dir) dir.close();
        return out;
    }

    File f = dir.openNextFile();
    while (f) {
        bool is_dir = f.isDirectory();
        std::string raw = f.name();
        f.close();

        std::string base = baseFilename(raw);
        if (!is_dir && !base.empty() && base[0] != '.' && endsWithTxtNoCase(base)) {
            SdTxtCandidate cand;
            cand.raw_name = base;
            cand.full_path = std::string(cfg::SD_DIR_TOTP) + "/" + base;
            cand.ascii_ok = totp_core::extractAsciiTxtName(base, cand.ascii_name, &cand.name_err);
            out.push_back(std::move(cand));
        }
        f = dir.openNextFile();
    }
    dir.close();

    std::sort(out.begin(), out.end(), [](const SdTxtCandidate& a, const SdTxtCandidate& b) {
        return a.raw_name < b.raw_name;
    });
    return out;
}

void drawWarningBanner(bool wifi_ok, bool time_ok) {
    if (wifi_ok && time_ok) return;

    auto& cv = ui::canvas();
    uint16_t bg = !wifi_ok ? cfg::COL_RED : cfg::COL_YELLOW;
    uint16_t fg = !wifi_ok ? cfg::COL_WHITE : cfg::COL_BG;
    const char* msg = !wifi_ok ? "! No Wi-Fi: Time incorrect" : "! Time not synced (S:Sync)";

    cv.fillRect(0, 21, cfg::SCREEN_W, 12, bg);
    cv.setTextSize(1);
    cv.setTextDatum(top_center);
    cv.setTextColor(fg, bg);
    cv.drawString(msg, cfg::SCREEN_W / 2, 23);
    cv.setTextDatum(top_left);
}

void runSdImportFlow(std::vector<totp_core::TotpEntry>& entries, int& selected_idx) {
    SdTotpGuard sd;
    if (!sd.mount()) {
        ui::showToast("SD Error", "No microSD card detected", "", cfg::COL_RED);
        return;
    }

    if (!SD.exists(cfg::SD_DIR_TOTP)) {
        SD.mkdir(cfg::SD_DIR_TOTP);
        ui::showToast("No TOTP Files", "Created /totp/ on SD",
                      "Put ASCII *.txt (1 secret/file)", cfg::COL_YELLOW);
        return;
    }

    std::vector<SdTxtCandidate> files = scanSdTotpDir();
    if (files.empty()) {
        ui::showToast("No TOTP Files", "No *.txt found in /totp/",
                      "1 secret per ASCII *.txt", cfg::COL_YELLOW);
        return;
    }

    int valid_count = 0;
    for (const auto& f : files) {
        if (f.ascii_ok) ++valid_count;
    }

    bool has_batch = (valid_count > 0);
    int total_rows = (has_batch ? 1 : 0) + static_cast<int>(files.size());
    int cursor = 0;
    int scroll = 0;
    constexpr int kVisRows = 5;

    ui::waitKeyRelease();
    while (true) {
        if (cursor < scroll) scroll = cursor;
        if (cursor >= scroll + kVisRows) scroll = cursor - kVisRows + 1;

        auto& cv = ui::canvas();
        cv.fillScreen(cfg::COL_BG);
        ui::drawHeader("Import SD /totp");

        for (int i = 0; i < kVisRows && (scroll + i) < total_rows; ++i) {
            int row = scroll + i;
            int y = 26 + i * 18;
            bool sel = (row == cursor);

            if (sel) {
                cv.fillRect(4, y - 2, 232, 16, cfg::COL_ORANGE);
            }

            if (has_batch && row == 0) {
                std::string label = "[ Import ALL valid (" + std::to_string(valid_count) + ") ]";
                cv.setTextColor(sel ? cfg::COL_BG : cfg::COL_GREEN,
                                sel ? cfg::COL_ORANGE : cfg::COL_BG);
                cv.drawString(ui::fitCols(label, 37).c_str(), 8, y + 2);
            } else {
                const auto& f = files[static_cast<size_t>(row - (has_batch ? 1 : 0))];
                if (f.ascii_ok) {
                    cv.setTextColor(sel ? cfg::COL_BG : cfg::COL_CREAM,
                                    sel ? cfg::COL_ORANGE : cfg::COL_BG);
                    cv.drawString(ui::fitCols(f.ascii_name + ".txt", 37).c_str(), 8, y + 2);
                } else {
                    cv.setTextColor(sel ? cfg::COL_BG : cfg::COL_RED,
                                    sel ? cfg::COL_ORANGE : cfg::COL_BG);
                    cv.drawString(ui::fitCols("[non-ASCII] " + f.raw_name, 37).c_str(), 8, y + 2);
                }
            }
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
            cursor = (cursor + total_rows - 1) % total_rows;
        } else if (k.down) {
            cursor = (cursor + 1) % total_rows;
        } else if (k.enter) {
            if (has_batch && cursor == 0) {
                int added = 0;
                int updated = 0;
                int skipped = 0;
                std::string last_err;

                for (const auto& f : files) {
                    if (!f.ascii_ok) {
                        ++skipped;
                        last_err = f.name_err;
                        continue;
                    }
                    std::string content, err;
                    if (!readSdTextFile(f.full_path, content, err)) {
                        ++skipped;
                        last_err = f.ascii_name + ": " + err;
                        continue;
                    }
                    totp_core::TotpEntry entry;
                    if (!totp_core::parseTotpFileContent(f.ascii_name, content, entry, &err)) {
                        ++skipped;
                        last_err = f.ascii_name + ": " + err;
                        continue;
                    }
                    int res = upsertEntry(entries, entry);
                    if (res == 1) ++added;
                    else if (res == 2) ++updated;
                    else {
                        ++skipped;
                        last_err = "Max 32 entries reached";
                    }
                }

                if ((added + updated) > 0) {
                    saveEntries(entries);
                    if (selected_idx >= static_cast<int>(entries.size())) {
                        selected_idx = static_cast<int>(entries.size()) - 1;
                    }
                    if (selected_idx < 0) selected_idx = 0;
                }

                std::string line1 = "Add:" + std::to_string(added) +
                                    " Upd:" + std::to_string(updated) +
                                    " Skip:" + std::to_string(skipped);
                ui::showToast("Import Done", line1, last_err,
                              (added + updated > 0) ? cfg::COL_GREEN : cfg::COL_YELLOW);
                return;
            } else {
                const auto& f = files[static_cast<size_t>(cursor - (has_batch ? 1 : 0))];
                if (!f.ascii_ok) {
                    ui::showToast("Invalid Filename", "ASCII filenames only",
                                  f.name_err, cfg::COL_RED);
                } else {
                    std::string content, err;
                    if (!readSdTextFile(f.full_path, content, err)) {
                        ui::showToast("Read Error", f.raw_name, err, cfg::COL_RED);
                    } else {
                        totp_core::TotpEntry entry;
                        if (!totp_core::parseTotpFileContent(f.ascii_name, content, entry, &err)) {
                            ui::showToast("Parse Error", f.raw_name, err, cfg::COL_RED);
                        } else {
                            int res = upsertEntry(entries, entry);
                            if (res == 0) {
                                ui::showToast("Storage Full", "Max 32 TOTP entries", "", cfg::COL_RED);
                            } else {
                                saveEntries(entries);
                                for (size_t i = 0; i < entries.size(); ++i) {
                                    if (entries[i].name == entry.name) {
                                        selected_idx = static_cast<int>(i);
                                        break;
                                    }
                                }
                                ui::showToast(res == 1 ? "Imported" : "Updated",
                                              entry.name,
                                              std::string(totp_core::algoLabel(entry.algo)) +
                                                  " / " + std::to_string(entry.digits) + "d / " +
                                                  std::to_string(entry.period) + "s",
                                              cfg::COL_GREEN);
                                return;
                            }
                        }
                    }
                }
            }
        }
        delay(25);
    }
}

void drawEmptyState(bool wifi_ok, bool time_ok) {
    auto& cv = ui::canvas();
    cv.fillScreen(cfg::COL_BG);
    ui::drawHeader("TOTP");
    drawWarningBanner(wifi_ok, time_ok);

    int y0 = (!wifi_ok || !time_ok) ? 42 : 34;
    cv.setTextSize(1);
    cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
    cv.drawString("No TOTP entries stored", 12, y0);
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString("Put *.txt in SD /totp/ folder", 12, y0 + 18);
    cv.drawString("1 secret per ASCII-named .txt", 12, y0 + 32);

    ui::drawHints("I:Import  S:Sync", "` back");
    cv.pushSprite(0, 0);
}

void drawBigCodeView(const std::vector<totp_core::TotpEntry>& entries, int idx,
                     bool wifi_ok, bool time_ok, uint64_t now_sec) {
    auto& cv = ui::canvas();
    cv.fillScreen(cfg::COL_BG);
    ui::drawHeader("TOTP");
    drawWarningBanner(wifi_ok, time_ok);

    bool has_banner = (!wifi_ok || !time_ok);
    int body_top = has_banner ? 36 : 24;

    const auto& e = entries[static_cast<size_t>(idx)];
    cv.setTextSize(1);
    cv.setTextColor(cfg::COL_CREAM, cfg::COL_BG);
    cv.drawString(ui::fitCols(e.name, 28).c_str(), 8, body_top);

    std::string pos_str = "[" + std::to_string(idx + 1) + "/" + std::to_string(entries.size()) + "]";
    cv.setTextDatum(top_right);
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString(pos_str.c_str(), 232, body_top);
    cv.setTextDatum(top_left);

    std::string code;
    uint32_t rem = e.period;
    bool code_ok = time_ok && totp_core::computeTotp(e, now_sec, code, &rem);

    std::string disp_code = code_ok
        ? totp_core::formatCodeSpaced(code)
        : totp_core::formatCodeSpaced(std::string(e.digits, '-'));
    uint16_t code_col = !code_ok ? cfg::COL_GRAY
                        : (rem <= 5 ? cfg::COL_YELLOW : cfg::COL_GREEN);

    cv.setTextSize(3);
    cv.setTextDatum(top_center);
    cv.setTextColor(code_col, cfg::COL_BG);
    cv.drawString(disp_code.c_str(), cfg::SCREEN_W / 2, body_top + 16);
    cv.setTextDatum(top_left);
    cv.setTextSize(1);

    // Countdown bar + remaining seconds
    int bar_x = 10;
    int bar_y = body_top + 48;
    int bar_w = 186;
    int bar_h = 6;
    cv.fillRect(bar_x, bar_y, bar_w, bar_h, cfg::COL_DIM);
    if (code_ok && e.period > 0) {
        int fill_w = static_cast<int>((static_cast<uint32_t>(bar_w) * rem) / e.period);
        fill_w = std::max(0, std::min(bar_w, fill_w));
        uint16_t bar_col = (rem <= 5) ? cfg::COL_RED : cfg::COL_GREEN;
        if (fill_w > 0) {
            cv.fillRect(bar_x, bar_y, fill_w, bar_h, bar_col);
        }
    }

    std::string rem_str = code_ok ? (std::to_string(rem) + "s") : "--s";
    cv.setTextDatum(top_right);
    cv.setTextColor(code_ok ? (rem <= 5 ? cfg::COL_RED : cfg::COL_CREAM) : cfg::COL_GRAY,
                    cfg::COL_BG);
    cv.drawString(rem_str.c_str(), 230, bar_y - 1);
    cv.setTextDatum(top_left);

    std::string meta = std::string(totp_core::algoLabel(e.algo)) + "  " +
                       std::to_string(e.period) + "s";
    cv.setTextColor(cfg::COL_GRAY, cfg::COL_BG);
    cv.drawString(meta.c_str(), 10, body_top + 61);
    cv.setTextDatum(top_right);
    cv.drawString(";/./,/. nav", 230, body_top + 61);
    cv.setTextDatum(top_left);

    ui::drawHints("I:Imp D:Del L:List S:Sync", "`:Back");
    cv.pushSprite(0, 0);
}

void drawListView(const std::vector<totp_core::TotpEntry>& entries, int idx, int& scroll,
                  bool wifi_ok, bool time_ok, uint64_t now_sec) {
    auto& cv = ui::canvas();
    cv.fillScreen(cfg::COL_BG);
    ui::drawHeader("TOTP List");
    drawWarningBanner(wifi_ok, time_ok);

    bool has_banner = (!wifi_ok || !time_ok);
    int body_top = has_banner ? 36 : 24;
    int vis_rows = has_banner ? 5 : 6;
    int row_h = 15;

    if (idx < scroll) scroll = idx;
    if (idx >= scroll + vis_rows) scroll = idx - vis_rows + 1;
    if (scroll < 0) scroll = 0;

    cv.setTextSize(1);
    for (int i = 0; i < vis_rows && (scroll + i) < static_cast<int>(entries.size()); ++i) {
        int r = scroll + i;
        int y = body_top + i * row_h;
        bool sel = (r == idx);
        const auto& e = entries[static_cast<size_t>(r)];

        if (sel) {
            cv.fillRect(4, y - 1, 232, 13, cfg::COL_ORANGE);
        }

        uint16_t bg = sel ? cfg::COL_ORANGE : cfg::COL_BG;
        uint16_t name_col = sel ? cfg::COL_BG : cfg::COL_CREAM;
        cv.setTextColor(name_col, bg);
        cv.drawString(ui::fitCols(e.name, 25).c_str(), 8, y + 2);

        std::string code;
        uint32_t rem = e.period;
        bool code_ok = time_ok && totp_core::computeTotp(e, now_sec, code, &rem);
        std::string code_str = code_ok ? code : std::string(e.digits, '-');
        uint16_t code_col = sel ? cfg::COL_BG
                            : (!code_ok ? cfg::COL_GRAY
                                        : (rem <= 5 ? cfg::COL_YELLOW : cfg::COL_GREEN));
        cv.setTextDatum(top_right);
        cv.setTextColor(code_col, bg);
        cv.drawString(code_str.c_str(), 232, y + 2);
        cv.setTextDatum(top_left);
    }

    ui::drawHints("En:Open I:Imp D:Del S:Sync", "L:Card");
    cv.pushSprite(0, 0);
}

}  // namespace

void runTotpApp() {
    std::vector<totp_core::TotpEntry> entries = loadEntries();
    int idx = 0;
    int scroll = 0;
    bool list_mode = false;
    bool dirty = true;
    uint64_t last_sec = 0;
    bool last_wifi = (WiFi.status() == WL_CONNECTED);
    bool last_time_ok = time_sync::isTimeSynced();

    ui::waitKeyRelease();
    while (true) {
        bool wifi_ok = (WiFi.status() == WL_CONNECTED);
        bool time_ok = time_sync::isTimeSynced();
        time_t raw_now = time(nullptr);
        uint64_t now_sec = (raw_now > 0) ? static_cast<uint64_t>(raw_now) : 0ULL;

        if (dirty || now_sec != last_sec || wifi_ok != last_wifi || time_ok != last_time_ok) {
            last_sec = now_sec;
            last_wifi = wifi_ok;
            last_time_ok = time_ok;
            dirty = false;

            if (entries.empty()) {
                drawEmptyState(wifi_ok, time_ok);
            } else {
                if (idx >= static_cast<int>(entries.size())) {
                    idx = static_cast<int>(entries.size()) - 1;
                }
                if (idx < 0) idx = 0;
                if (list_mode) {
                    drawListView(entries, idx, scroll, wifi_ok, time_ok, now_sec);
                } else {
                    drawBigCodeView(entries, idx, wifi_ok, time_ok, now_sec);
                }
            }
        }

        KeyInput k = ui::pollInput();
        ui::applyMenuNav(k);
        if (k.esc || k.btn_g0) {
            ui::waitKeyRelease();
            return;
        }

        if (!entries.empty()) {
            int n = static_cast<int>(entries.size());
            if (k.up || k.left) {
                idx = (idx + n - 1) % n;
                dirty = true;
            } else if (k.down || k.right) {
                idx = (idx + 1) % n;
                dirty = true;
            } else if (k.enter && list_mode) {
                list_mode = false;
                dirty = true;
            }
        }

        if (k.ch != 0) {
            char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch)));
            if (lc == 'i') {
                runSdImportFlow(entries, idx);
                dirty = true;
                ui::waitKeyRelease();
            } else if (lc == 'l' && !entries.empty()) {
                list_mode = !list_mode;
                dirty = true;
            } else if (lc == 'd' && !entries.empty()) {
                const std::string target_name = entries[static_cast<size_t>(idx)].name;
                if (ui::promptConfirm("Delete TOTP?", target_name, "Remove from device?")) {
                    entries.erase(entries.begin() + idx);
                    saveEntries(entries);
                    if (idx >= static_cast<int>(entries.size()) && idx > 0) {
                        --idx;
                    }
                }
                dirty = true;
                ui::waitKeyRelease();
            } else if (lc == 's') {
                if (WiFi.status() == WL_CONNECTED) {
                    std::string msg;
                    bool ok = time_sync::syncWithUi(8000, &msg);
                    ui::showToast(ok ? "Time Synced" : "Sync Failed", msg, "",
                                  ok ? cfg::COL_GREEN : cfg::COL_RED);
                } else {
                    ui::showToast("Wi-Fi Offline", "Connect Wi-Fi to sync time", "",
                                  cfg::COL_YELLOW);
                }
                dirty = true;
                ui::waitKeyRelease();
            }
        }

        delay(40);
    }
}
