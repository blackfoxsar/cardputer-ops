/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 */
#pragma once

#include <stdint.h>

namespace usb_role {

enum class Role : uint8_t {
    DEVICE = 0,
    HOST = 1,
};

// 从 NVS 读取启动角色并缓存到当前运行期状态，应在 setup() 最早期调用
void initFromNvs();

Role currentRole();
bool isHostMode();

bool setNextBootRole(Role role);
[[noreturn]] void rebootToRole(Role role);

}  // namespace usb_role
