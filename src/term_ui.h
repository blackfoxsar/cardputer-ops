/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

#include "config.h"
#include "ui_common.h"
#include "vt100_term.h"

namespace term_ui {

// 共享的 VT100 终端缓冲实例（供 SSH 与 Serial Console 复用，避免重复占用约 23KB 内存）
VT100Term& term();

void render(const std::string& header_left,
            const char* status_tag = nullptr,
            uint16_t status_col = cfg::COL_GREEN,
            const char* log_tag = nullptr,
            uint16_t log_col = cfg::COL_GREEN);

// 将本地按键编码为待发送字节序列；tx_newline: 0=CR, 1=CRLF, 2=LF
size_t encodeKey(const KeyInput& k, uint8_t out[4], uint8_t tx_newline = 0, bool esc_as_byte = true);

}  // namespace term_ui
