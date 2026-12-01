/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 *
 * USB Host 串口驱动封装（基于 arduino-esp32 内置 USBHost / USBHostSerial 与 TinyUSB）。
 * 本头文件保持纯 C++ 接口，不暴露 TinyUSB 或 M5Cardputer 头文件以避免宏冲突。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

#include "transport.h"

struct SerialProfile {
    std::string name = "Generic 9600 8N1";
    uint32_t baud = 9600;
    uint8_t data_bits = 8;   // 5..8
    char parity = 'N';       // 'N', 'E', 'O'
    uint8_t stop_bits = 1;   // 1 或 2
    bool flow_ctrl = false;
    uint8_t tx_newline = 0;  // 0=CR, 1=CRLF, 2=LF
    bool local_echo = false;
};

enum class UsbChipKind {
    NONE = 0,
    CDC_ACM,
    FTDI,
    CP210X,
    CH34X,
    PL2303,
    UNSUPPORTED,
};

struct UsbSerialDeviceInfo {
    bool host_started = false;
    bool attached = false;
    bool hub_attached = false;
    bool unsupported_attached = false;
    uint8_t daddr = 0;
    uint8_t itf_num = 0;
    uint16_t vid = 0;
    uint16_t pid = 0;
    UsbChipKind chip = UsbChipKind::NONE;
    std::string chip_label;
};

namespace usb_serial {

// 初始化 USB Host 与 USBHostSerialClass（仅在 Host 模式下于 setup() 早期调用）
bool initHost();
bool hostStarted();

// 在 UI 主循环中周期性调用，以推进 TinyUSB Host 事件并刷新设备状态
void poll();

UsbSerialDeviceInfo deviceInfo();
std::string formatParamsSummary(const SerialProfile& p);
std::string formatVidPid(uint16_t vid, uint16_t pid);

}  // namespace usb_serial

class UsbSerialTransport : public ITransport {
public:
    void setProfile(const SerialProfile& profile);
    const SerialProfile& profile() const { return profile_; }

    bool begin() override;
    void end() override;
    bool connected() override;
    size_t available() override;
    size_t read(uint8_t* buf, size_t max_len) override;
    size_t write(const uint8_t* buf, size_t len) override;
    bool sendBreak(uint16_t ms = 250) override;
    const char* name() const override { return "usb-serial"; }

    const std::string& lastError() const { return last_error_; }

private:
    SerialProfile profile_;
    bool active_ = false;
    uint8_t bound_daddr_ = 0;
    uint8_t bound_itf_num_ = 0;
    uint8_t bound_cdc_idx_ = 0;
    UsbChipKind bound_chip_ = UsbChipKind::NONE;
    std::string last_error_;
};
