#include <Arduino.h>
#include <libssh_esp32.h>

#include "hid_keyboard.h"
#include "ui_shell.h"
#include "usb_role.h"
#include "usb_serial_host.h"

namespace {
UiShell g_ui;
}

void setup() {
    // 禁止在此调用 Serial.begin()：在 ARDUINO_USB_CDC_ON_BOOT=0 下 Serial 会占用 UART0 (GPIO43)，
    // 而 Cardputer-Adv 的 GPIO43 为 ES8311 I2S pin_ws，调用会导致音频/麦克风冲突。
    usb_role::initFromNvs();
    if (usb_role::isHostMode()) {
        usb_serial::initHost();
    } else {
        hid_kb::initUsb();
    }
    libssh_begin();
    g_ui.begin();
}

void loop() {
    g_ui.tick();
}
