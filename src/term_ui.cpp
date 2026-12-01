/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 */
#include "term_ui.h"

#include <M5Cardputer.h>
#include <WiFi.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <utility>

#include "time_sync.h"

namespace {

VT100Term g_shared_term(cfg::TERM_COLS, cfg::TERM_ROWS);

uint16_t termPaletteColor(uint8_t idx, bool bold) {
    static constexpr uint16_t kAnsi16[16] = {
        0x0000, 0xA800, 0x0540, 0xAA80, 0x0015, 0xA815, 0x0555, 0xEF7D,
        0x52AA, 0xF800, 0x07E0, 0xFFE0, 0x54DF, 0xF81F, 0x07FF, 0xFFFF,
    };
    uint8_t c = idx & 0x0F;
    if (bold && c < 8) c += 8;
    return kAnsi16[c];
}

void drawCompactWifiIcon(M5Canvas& cv, int x, bool connected) {
    int cx = x + 5;
    int cy = 11;
    uint16_t col = connected ? cfg::COL_GREEN : cfg::COL_GRAY;
    cv.fillCircle(cx, cy, 1, col);
    cv.fillArc(cx, cy, 3, 2, 225.0f, 315.0f, col);
    cv.fillArc(cx, cy, 6, 5, 225.0f, 315.0f, col);
    cv.fillArc(cx, cy, 8, 7, 225.0f, 315.0f, col);
    if (!connected) {
        cv.drawLine(x, 2, x + 10, 12, cfg::COL_RED);
    }
}

}  // namespace

namespace term_ui {

VT100Term& term() {
    return g_shared_term;
}

void render(const std::string& header_left,
            const char* status_tag,
            uint16_t status_col,
            const char* log_tag,
            uint16_t log_col) {
    auto& cv = ui::canvas();
    cv.fillRect(0, 0, cfg::SCREEN_W, cfg::TERM_BAR_H, cfg::COL_DARK);
    cv.fillRect(0, cfg::TERM_BAR_H - 1, cfg::SCREEN_W, 1, cfg::COL_ORANGE);
    cv.setTextSize(1);

    int pct = ui::readBatteryPct();
    std::string bat = ui::batteryText(pct);
    int bat_px = static_cast<int>(bat.size()) * 6;

    cv.setTextDatum(top_right);
    cv.setTextColor(ui::batteryColor(pct), cfg::COL_DARK);
    cv.drawString(bat.c_str(), cfg::SCREEN_W - 4, 3);

    int icon_x = cfg::SCREEN_W - 4 - bat_px - 15;
    drawCompactWifiIcon(cv, icon_x, WiFi.status() == WL_CONNECTED);

    std::string clk = time_sync::formatClockHm();
    int clk_x = icon_x - 4;
    cv.setTextColor(time_sync::isTimeSynced() ? cfg::COL_CREAM : cfg::COL_GRAY, cfg::COL_DARK);
    cv.drawString(clk.c_str(), clk_x, 3);

    int right_edge = clk_x - static_cast<int>(clk.size()) * 6 - 4;
    int sb_off = g_shared_term.viewOffset();
    if (sb_off > 0) {
        std::string sb_tag = "[-" + std::to_string(sb_off) + "]";
        cv.setTextColor(cfg::COL_YELLOW, cfg::COL_DARK);
        cv.drawString(sb_tag.c_str(), right_edge, 3);
        right_edge -= static_cast<int>(sb_tag.size()) * 6 + 4;
    }
    if (log_tag && *log_tag) {
        cv.setTextColor(log_col, cfg::COL_DARK);
        cv.drawString(log_tag, right_edge, 3);
        right_edge -= static_cast<int>(std::strlen(log_tag)) * 6 + 4;
    }
    if (status_tag && *status_tag) {
        cv.setTextColor(status_col, cfg::COL_DARK);
        cv.drawString(status_tag, right_edge, 3);
        right_edge -= static_cast<int>(std::strlen(status_tag)) * 6 + 4;
    }

    cv.setTextDatum(top_left);
    size_t max_hdr_cols = static_cast<size_t>(std::max(4, (right_edge - 6) / 6));
    cv.setTextColor(cfg::COL_ORANGE, cfg::COL_DARK);
    cv.drawString(ui::fitCols(header_left, max_hdr_cols).c_str(), 4, 3);

    bool show_cur = (sb_off == 0) && g_shared_term.cursorVisible();
    for (int r = 0; r < g_shared_term.rows(); ++r) {
        int y = cfg::TERM_BAR_H + r * 8;
        for (int c = 0; c < g_shared_term.cols(); ++c) {
            const auto& cell = g_shared_term.viewCell(r, c);
            bool is_cur = show_cur && (r == g_shared_term.cursorRow() && c == g_shared_term.cursorCol());
            uint16_t fg = termPaletteColor(cell.fg, cell.bold());
            uint16_t bg = termPaletteColor(cell.bg, false);
            if (cell.inverse() || is_cur) {
                std::swap(fg, bg);
                if (is_cur && fg == bg) {
                    bg = cfg::COL_ORANGE;
                    fg = cfg::COL_BG;
                }
            }
            int x = c * 6;
            cv.fillRect(x, y, 6, 8, bg);
            if (cell.ch != ' ') {
                cv.setTextColor(fg, bg);
                char buf[2] = {cell.ch, 0};
                cv.drawString(buf, x, y);
            }
        }
    }
    g_shared_term.clearDirty();
    cv.pushSprite(0, 0);
}

size_t encodeKey(const KeyInput& k, uint8_t out[4], uint8_t tx_newline, bool esc_as_byte) {
    if (k.up) { out[0] = 0x1B; out[1] = '['; out[2] = 'A'; return 3; }
    if (k.down) { out[0] = 0x1B; out[1] = '['; out[2] = 'B'; return 3; }
    if (k.right) { out[0] = 0x1B; out[1] = '['; out[2] = 'C'; return 3; }
    if (k.left) { out[0] = 0x1B; out[1] = '['; out[2] = 'D'; return 3; }
    if (k.enter) {
        if (tx_newline == 1) {
            out[0] = '\r';
            out[1] = '\n';
            return 2;
        }
        if (tx_newline == 2) {
            out[0] = '\n';
            return 1;
        }
        out[0] = '\r';
        return 1;
    }
    if (k.del) { out[0] = 0x7F; return 1; }
    if (k.tab) { out[0] = '\t'; return 1; }
    if (k.esc) {
        if (!esc_as_byte) return 0;
        out[0] = 0x1B;
        return 1;
    }
    if (k.ctrl && k.ch != 0) {
        char lc = static_cast<char>(std::tolower(static_cast<unsigned char>(k.ch)));
        if (lc >= 'a' && lc <= 'z') {
            out[0] = static_cast<uint8_t>(lc - 'a' + 1);
            return 1;
        }
        if (lc == '[') { out[0] = 0x1B; return 1; }
        if (lc == '\\') { out[0] = 0x1C; return 1; }
        if (lc == ']') { out[0] = 0x1D; return 1; }
        return 0;
    }
    if (k.ch != 0) {
        out[0] = static_cast<uint8_t>(k.ch);
        return 1;
    }
    return 0;
}

}  // namespace term_ui
