/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 */
#include "usb_role.h"

#include <Arduino.h>
#include <Preferences.h>

namespace {

constexpr const char* kNvsNamespace = "usb_role";
constexpr const char* kNvsKeyMode = "mode";

usb_role::Role g_active_role = usb_role::Role::DEVICE;

}  // namespace

namespace usb_role {

void initFromNvs() {
    Preferences prefs;
    if (prefs.begin(kNvsNamespace, true)) {
        uint8_t val = prefs.getUChar(kNvsKeyMode, static_cast<uint8_t>(Role::DEVICE));
        g_active_role = (val == static_cast<uint8_t>(Role::HOST)) ? Role::HOST : Role::DEVICE;
        prefs.end();
    } else {
        g_active_role = Role::DEVICE;
    }
}

Role currentRole() {
    return g_active_role;
}

bool isHostMode() {
    return g_active_role == Role::HOST;
}

bool setNextBootRole(Role role) {
    Preferences prefs;
    if (!prefs.begin(kNvsNamespace, false)) {
        return false;
    }
    size_t written = prefs.putUChar(kNvsKeyMode, static_cast<uint8_t>(role));
    prefs.end();
    return written > 0;
}

void rebootToRole(Role role) {
    setNextBootRole(role);
    delay(80);
    ESP.restart();
    for (;;) {
        delay(100);
    }
}

}  // namespace usb_role
