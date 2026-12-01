/*
 * Copyright 2026 cardputer-ops contributors
 * Licensed under the Apache License, Version 2.0 (the "License");
 *
 * USB Host serial backend built on arduino-esp32 USBHost / USBHostSerial (Apache-2.0)
 * and TinyUSB Host stack (MIT).
 *
 * Note: Keep this translation unit free of <M5Cardputer.h> to avoid KEY_* macro collisions.
 */
#include "usb_serial_host.h"

#include <Arduino.h>
#include <USBHost.h>
#include <USBHostSerial.h>

#include <cstdio>

#include "class/cdc/cdc.h"
#include "class/cdc/cdc_host.h"
#include "class/cdc/serial/cp210x.h"
#include "class/cdc/serial/ftdi_sio.h"
#include "host/usbh.h"
#include "tusb.h"

namespace {

// 仅在 Host 模式下动态构造，避免 Device 模式下影响链接或占用回调状态
USBHostSerialClass* g_host_serial = nullptr;
bool g_host_started = false;
UsbSerialDeviceInfo g_cached_info;

uint8_t mapStopBits(uint8_t stop_bits) {
    return (stop_bits == 2) ? CDC_LINE_CODING_STOP_BITS_2 : CDC_LINE_CODING_STOP_BITS_1;
}

uint8_t mapParity(char parity) {
    if (parity == 'E' || parity == 'e') return CDC_LINE_CODING_PARITY_EVEN;
    if (parity == 'O' || parity == 'o') return CDC_LINE_CODING_PARITY_ODD;
    return CDC_LINE_CODING_PARITY_NONE;
}

uint8_t clampDataBits(uint8_t bits) {
    if (bits < 5) return 5;
    if (bits > 8) return 8;
    return bits;
}

UsbChipKind classifyMountedChip(uint8_t cdc_idx, uint16_t vid, std::string& out_label) {
    tuh_itf_info_t info{};
    if (tuh_cdc_itf_get_info(cdc_idx, &info) && info.desc.bInterfaceClass == TUSB_CLASS_CDC) {
        out_label = "CDC-ACM";
        return UsbChipKind::CDC_ACM;
    }
    if (vid == 0x0403) {
        out_label = "FTDI";
        return UsbChipKind::FTDI;
    }
    if (vid == 0x10C4 || vid == 0x10C5) {
        out_label = "CP210x";
        return UsbChipKind::CP210X;
    }
    if (vid == 0x1A86 || vid == 0x4348) {
        out_label = "CH34x";
        return UsbChipKind::CH34X;
    }
    out_label = "USB Serial";
    return UsbChipKind::CDC_ACM;
}

uint16_t ftdiEncodeDataWord(const SerialProfile& p) {
    uint16_t val = clampDataBits(p.data_bits);
    if (p.parity == 'O' || p.parity == 'o') {
        val |= FTDI_SIO_SET_DATA_PARITY_ODD;
    } else if (p.parity == 'E' || p.parity == 'e') {
        val |= FTDI_SIO_SET_DATA_PARITY_EVEN;
    } else {
        val |= FTDI_SIO_SET_DATA_PARITY_NONE;
    }
    if (p.stop_bits == 2) {
        val |= FTDI_SIO_SET_DATA_STOP_BITS_2;
    } else {
        val |= FTDI_SIO_SET_DATA_STOP_BITS_1;
    }
    return val;
}

bool sendControlSync(uint8_t daddr, uint8_t bmRequestType, uint8_t bRequest,
                     uint16_t wValue, uint16_t wIndex) {
    tusb_control_request_t req{};
    req.bmRequestType = bmRequestType;
    req.bRequest = bRequest;
    req.wValue = wValue;
    req.wIndex = wIndex;
    req.wLength = 0;

    xfer_result_t result = XFER_RESULT_INVALID;
    tuh_xfer_t xfer{};
    xfer.daddr = daddr;
    xfer.ep_addr = 0;
    xfer.setup = &req;
    xfer.buffer = nullptr;
    xfer.complete_cb = nullptr;
    xfer.user_data = reinterpret_cast<uintptr_t>(&result);

    if (!tuh_control_xfer(&xfer)) {
        return false;
    }
    return result == XFER_RESULT_SUCCESS;
}

bool applyLineCodingToDevice(USBHostSerialClass* ser, uint8_t cdc_idx, const SerialProfile& p) {
    uint32_t baud = p.baud ? p.baud : 9600;
    uint8_t stop_bits = mapStopBits(p.stop_bits);
    uint8_t parity = mapParity(p.parity);
    uint8_t data_bits = clampDataBits(p.data_bits);

    if (ser->setLineCoding(baud, stop_bits, parity, data_bits)) {
        return true;
    }

    // FTDI 与 CP210x 未实现 tuh_cdc_set_line_coding，回退至分步设置波特率和数据位格式
    if (tuh_cdc_set_baudrate_sync(cdc_idx, baud) != XFER_RESULT_SUCCESS) {
        return false;
    }
    (void)tuh_cdc_set_data_format_sync(cdc_idx, stop_bits, parity, data_bits);
    return true;
}

void refreshDeviceInfo() {
    UsbSerialDeviceInfo next;
    next.host_started = g_host_started;

    if (!g_host_started || !g_host_serial) {
        g_cached_info = next;
        return;
    }

    if (g_host_serial->mounted()) {
        next.attached = true;
        next.daddr = g_host_serial->devAddr();
        next.itf_num = g_host_serial->interfaceNumber();
        uint16_t vid = 0;
        uint16_t pid = 0;
        if (tuh_vid_pid_get(next.daddr, &vid, &pid)) {
            next.vid = vid;
            next.pid = pid;
        }
        next.chip = classifyMountedChip(g_host_serial->cdcIndex(), next.vid, next.chip_label);
        g_cached_info = next;
        return;
    }

    // 未识别到可挂载的 CDC/VCP 设备时，扫描已枚举 USB 设备以区分 Hub 与不支持的芯片
    for (uint8_t daddr = 1; daddr <= CFG_TUH_DEVICE_MAX; ++daddr) {
        if (!tuh_mounted(daddr)) continue;
        tusb_desc_device_t desc{};
        if (!tuh_descriptor_get_device_local(daddr, &desc)) continue;
        if (desc.bDeviceClass == TUSB_CLASS_HUB) {
            next.hub_attached = true;
            continue;
        }
        next.unsupported_attached = true;
        next.daddr = daddr;
        next.vid = desc.idVendor;
        next.pid = desc.idProduct;
        if (desc.idVendor == 0x067B) {
            next.chip = UsbChipKind::PL2303;
            next.chip_label = "PL2303";
        } else {
            next.chip = UsbChipKind::UNSUPPORTED;
            next.chip_label = "Unsupported";
        }
        break;
    }

    g_cached_info = next;
}

}  // namespace

namespace usb_serial {

bool initHost() {
    if (g_host_started) {
        return true;
    }
    if (!g_host_serial) {
        g_host_serial = new USBHostSerialClass();
    }
    // 先调用 begin(0) 避免枚举时自动覆盖用户选定的波特率，仅在打开会话时配置线参数
    g_host_serial->begin(0);
    g_host_serial->setTxTimeoutMs(50);

    if (!USBHost.begin()) {
        g_host_started = false;
        refreshDeviceInfo();
        return false;
    }
    g_host_started = true;
    refreshDeviceInfo();
    return true;
}

bool hostStarted() {
    return g_host_started;
}

void poll() {
    if (g_host_started) {
        USBHost.task();
    }
    refreshDeviceInfo();
}

UsbSerialDeviceInfo deviceInfo() {
    return g_cached_info;
}

std::string formatParamsSummary(const SerialProfile& p) {
    char par = (p.parity == 'E' || p.parity == 'O') ? p.parity : 'N';
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lu %u%c%u",
                  static_cast<unsigned long>(p.baud ? p.baud : 9600),
                  static_cast<unsigned>(clampDataBits(p.data_bits)),
                  par,
                  static_cast<unsigned>(p.stop_bits == 2 ? 2 : 1));
    return buf;
}

std::string formatVidPid(uint16_t vid, uint16_t pid) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04X:%04X",
                  static_cast<unsigned>(vid), static_cast<unsigned>(pid));
    return buf;
}

}  // namespace usb_serial

void UsbSerialTransport::setProfile(const SerialProfile& profile) {
    profile_ = profile;
}

bool UsbSerialTransport::begin() {
    end();
    last_error_.clear();

    if (!g_host_started || !g_host_serial) {
        last_error_ = "USB Host not started";
        return false;
    }
    usb_serial::poll();
    if (!g_host_serial->mounted()) {
        last_error_ = "No USB serial device";
        return false;
    }

    UsbSerialDeviceInfo info = usb_serial::deviceInfo();
    uint8_t cdc_idx = g_host_serial->cdcIndex();

    (void)g_host_serial->readClear();
    if (!applyLineCodingToDevice(g_host_serial, cdc_idx, profile_)) {
        last_error_ = "Failed to set baud/format";
        return false;
    }
    (void)g_host_serial->connectDefault();

    bound_daddr_ = info.daddr;
    bound_itf_num_ = info.itf_num;
    bound_cdc_idx_ = cdc_idx;
    bound_chip_ = info.chip;
    active_ = true;
    return true;
}

void UsbSerialTransport::end() {
    if (active_ && g_host_serial && g_host_serial->mounted() &&
        g_host_serial->devAddr() == bound_daddr_) {
        (void)g_host_serial->disconnectControl();
    }
    active_ = false;
    bound_daddr_ = 0;
    bound_itf_num_ = 0;
    bound_cdc_idx_ = 0;
    bound_chip_ = UsbChipKind::NONE;
}

bool UsbSerialTransport::connected() {
    return active_ && g_host_serial && g_host_serial->mounted() &&
           g_host_serial->devAddr() == bound_daddr_;
}

size_t UsbSerialTransport::available() {
    if (!connected()) return 0;
    int n = g_host_serial->available();
    return n > 0 ? static_cast<size_t>(n) : 0;
}

size_t UsbSerialTransport::read(uint8_t* buf, size_t max_len) {
    if (!connected() || !buf || max_len == 0) return 0;
    return g_host_serial->read(buf, max_len);
}

size_t UsbSerialTransport::write(const uint8_t* buf, size_t len) {
    if (!connected() || !buf || len == 0) return 0;
    size_t n = g_host_serial->write(buf, len);
    g_host_serial->flush();
    return n;
}

bool UsbSerialTransport::sendBreak(uint16_t ms) {
    if (!connected()) return false;
    uint16_t dur = (ms < 50) ? 50 : (ms > 2000 ? 2000 : ms);

    if (bound_chip_ == UsbChipKind::FTDI) {
        uint16_t base_val = ftdiEncodeDataWord(profile_);
        uint16_t w_idx = static_cast<uint16_t>(bound_itf_num_ + 1);
        if (!sendControlSync(bound_daddr_, FTDI_SIO_SET_DATA_REQUEST_TYPE,
                             FTDI_SIO_SET_DATA_REQUEST, base_val | FTDI_SIO_SET_BREAK, w_idx)) {
            return false;
        }
        delay(dur);
        return sendControlSync(bound_daddr_, FTDI_SIO_SET_DATA_REQUEST_TYPE,
                               FTDI_SIO_SET_DATA_REQUEST, base_val, w_idx);
    }

    if (bound_chip_ == UsbChipKind::CP210X) {
        if (!sendControlSync(bound_daddr_, 0x41, CP210X_SET_BREAK,
                             CP210X_BREAK_ON, bound_itf_num_)) {
            return false;
        }
        delay(dur);
        return sendControlSync(bound_daddr_, 0x41, CP210X_SET_BREAK,
                               CP210X_BREAK_OFF, bound_itf_num_);
    }

    if (bound_chip_ == UsbChipKind::CH34X) {
        // CH34x 通过临时降波特率发送 0x00 近似产生长低电平 Break
        if (tuh_cdc_set_baudrate_sync(bound_cdc_idx_, 300) != XFER_RESULT_SUCCESS) {
            return false;
        }
        uint8_t zero = 0x00;
        g_host_serial->write(&zero, 1);
        g_host_serial->flush();
        delay(45);
        return applyLineCodingToDevice(g_host_serial, bound_cdc_idx_, profile_);
    }

    // 标准 CDC-ACM SEND_BREAK (0x23)
    return sendControlSync(bound_daddr_, 0x21, CDC_REQUEST_SEND_BREAK, dur, bound_itf_num_);
}
