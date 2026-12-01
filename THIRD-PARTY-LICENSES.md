# Third-Party Licenses

This repository's own source code (`src/`, configuration, and templates) is licensed under the **Apache License, Version 2.0** (see [`LICENSE`](LICENSE)).

When building the firmware with PlatformIO, external third-party libraries and framework components are fetched and statically linked into the compiled binary. No prebuilt firmware binaries are distributed in this repository.

## Library Dependencies (`platformio.ini`)

| Library | Version / Spec | License | Source | Notes |
|---|---|---|---|---|
| `m5stack/M5Cardputer` | `^1.1.1` | MIT | https://github.com/m5stack/M5Cardputer | Cardputer / Cardputer-Adv board support & `TCA8418KeyboardReader` matrix driver |
| `m5stack/M5Unified` | latest | MIT | https://github.com/m5stack/M5Unified | Unified M5Stack hardware abstraction |
| `m5stack/M5GFX` | latest | MIT | https://github.com/m5stack/M5GFX | Display & graphics library |
| `IRremote` | transitive (via `M5Cardputer`) | MIT | https://github.com/Arduino-IRremote/Arduino-IRremote | Pulled transitively by `M5Cardputer`; not directly included in `src/` |
| `ewpa/LibSSH-ESP32` | `libssh 0.11.5` | LGPL-2.1-or-later | https://github.com/ewpa/LibSSH-ESP32 (wrapping https://www.libssh.org/) | SSH client engine statically linked in `ssh_engine.cpp` |

## Vendored Source (`src/third_party/`)

| Component | Version | License | Source | Notes |
|---|---|---|---|---|
| `dr_mp3` by David Reid | v0.7.5 | Public Domain (Unlicense) or MIT-0 | https://github.com/mackron/dr_libs (based on `minimp3`, CC0) | Single-header MP3 decoder vendored at `src/third_party/dr_mp3.h` |

## Platform & Framework Components (`espressif32` / Arduino)

- **arduino-esp32** core (`v3.3.12`): LGPL-2.1-or-later — https://github.com/espressif/arduino-esp32
  - **USB / USBCDC / USBHID** (`cores/esp32/USB.{h,cpp}`, `cores/esp32/USBCDC.{h,cpp}`, `libraries/USB/src/USBHID.{h,cpp}`): Apache-2.0 (Espressif Systems, https://github.com/espressif/arduino-esp32), backed by **TinyUSB** (MIT, https://github.com/hathach/tinyusb); `USBCDC` is adopted in `src/hid_keyboard.cpp`
  - **USBHost / USBHostSerial** (`cores/esp32/USBHost.{h,cpp}`, `libraries/USB/src/USBHostSerial.{h,cpp}`): Apache-2.0 (Espressif Systems, https://github.com/espressif/arduino-esp32), backed by **TinyUSB Host** (`host/usbh.h`, `class/cdc/cdc*.h`, `class/cdc/serial/{ftdi_sio,cp210x}.h` for `CDC-ACM` / `FTDI` / `CP210x` / `CH34x` / `Hub`, MIT, https://github.com/hathach/tinyusb), adopted for USB Host serial console in `src/usb_serial_host.cpp`
  - **Preferences** (`libraries/Preferences/src/Preferences.{h,cpp}`): Apache-2.0 (Espressif Systems, https://github.com/espressif/arduino-esp32), backed by ESP-IDF NVS (Apache-2.0), adopted for NVS USB boot-role persistence in `src/usb_role.cpp`
  - **USBHIDKeyboard** (`libraries/USB/src/USBHIDKeyboard.{h,cpp}`): LGPL-2.1-or-later (Arduino LLC / Peter Barrett, originated from https://github.com/arduino-libraries/Keyboard, bundled in https://github.com/espressif/arduino-esp32), adopted for USB wired HID keyboard emulation in `src/hid_keyboard.cpp`
  - **BLE / BLEHIDDevice / BLESecurity** (`libraries/BLE/src/BLEHIDDevice.{h,cpp}`, `BLESecurity.{h,cpp}`, `BLEDevice.{h,cpp}`, `BLEServer.{h,cpp}`, and NimBLE HOGP setup pattern from `libraries/BLE/examples/Server_Gamepad/Server_Gamepad.ino`): Apache-2.0 (Espressif Systems, Neil Kolban, chegewara, Ryan Powell & `NimBLE-Arduino` contributors — https://github.com/espressif/arduino-esp32 & https://github.com/h2zero/NimBLE-Arduino), natively backed by **Apache NimBLE** (Apache-2.0, https://github.com/apache/mynewt-nimble), adopted for BLE HOGP keyboard emulation in `src/hid_keyboard.cpp`
- **ESP-IDF / mbedTLS**: Apache-2.0 — https://github.com/espressif/esp-idf / https://github.com/Mbed-TLS/mbedtls
- **FreeRTOS**: MIT — https://github.com/FreeRTOS/FreeRTOS-Kernel
- **lwIP**: BSD-3-Clause — https://savannah.nongnu.org/projects/lwip/
- **FatFs**: FatFs License (permissive) — http://elm-chan.org/fsw/ff/
- **Espressif Wi-Fi / PHY binary blobs**: Espressif proprietary binary libraries (redistributable under Espressif's license terms via https://github.com/espressif/arduino-esp32)

## Distribution Notice

- No GPL-licensed code is linked into the firmware.
- `LibSSH-ESP32` (**LGPL-2.1-or-later**), the arduino-esp32 core (**LGPL-2.1-or-later**), and `USBHIDKeyboard` (**LGPL-2.1-or-later**) are statically linked. The LGPL relinking requirement is satisfied because the complete application source and `platformio.ini` are provided, allowing users to rebuild and relink against modified versions of these libraries.
- Espressif Wi-Fi / PHY binary blobs are redistributable under Espressif's license terms.
- This repository distributes source code only.
