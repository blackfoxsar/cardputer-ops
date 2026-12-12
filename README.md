# cardputer-ops

Native C++ all-in-one firmware for the **M5Stack Cardputer-Adv** (ESP32-S3, TCA8418 I2C matrix keyboard, ES8311 audio codec, 8 MB Flash), built with PlatformIO, `M5Cardputer`, and `LibSSH-ESP32` (`libssh 0.11.5` with mbedTLS hardware acceleration).

## Built-in Apps

The launcher uses a two-column grid (`1-8` hotkeys or `; . , /` navigation + `Enter`), with a persistent top-right status bar across every screen showing current time (`HH:mm`), Wi-Fi status icon, and battery percentage (`GPIO10`), plus the current date (`yyyy-MM-dd`) on the home screen. Most screens exit/go back directly via `` ` `` (as well as `Fn+\`` or `BtnG0`), while SSH terminal, USB Serial terminal, Text Editor, text input prompts, and Sudoku gameplay retain `Fn+\`` / `BtnG0`.

1. **SSH Client**
   - **Quick-connect host list**: Stores host profiles (Host, User, Password, Port, Key file, Legacy flag, Alias), showing `[L]`/`[K]`/`[P]` badges and `Enter:Go N:New E:Edit D:Del` hints.
   - **Terminal scrollback paging**: Keeps 120 lines of history; press `Opt+;` / `Opt+.` to page up/down locally without transmitting `Opt` sequences to the remote host.
   - **Strict Modern SSH & per-protocol Legacy compatibility**: Modern mode enforces NSA-aligned minimums (`RSA >= 3072` via `rsa-sha2-512`/`rsa-sha2-256`, `ECDSA P-384`/`P-521`, `Ed25519`, `curve25519-sha256`, `ecdh-sha2-nistp384/521`, `dh-group16/18-sha512`, `aes256/128-gcm`, `aes*-ctr`, and `hmac-sha2-*-etm`). Enabling `Legacy SSH` on a host reveals a `Legacy Algos` checklist to opt in only to required legacy protocols (`rsa-2048`, `rsa-1024`, `ssh-rsa`, `p256`, `dh14-sha256`, `dhgex-sha256`, `dh14-sha1`, `dhgex-sha1`, `dh1-sha1`, `hmac-sha2`, `hmac-sha1`, `aes-cbc`, `3des-cbc`).
   - **SD terminal session logging**: When `SD Session Log` is enabled, ANSI escape sequences are stripped and sessions are written to `/ssh/logs/<host-or-ip>/yyyyMMdd_HHmmss.log` on microSD.
   - **Key-based authentication**: Generate **Ed25519**, **ECDSA P-384**, **RSA-3072**, **RSA-4096**, or legacy **ECDSA P-256** / **RSA-2048** key pairs on-device (saved to internal LittleFS `/keys/`), with algorithm tags shown right-aligned in the key list. Press `E` on a key to export it (private+`.pub` or `.pub` only) to `/sd/ssh/keys/`, or press `I` in the key list to import individual or all keys from `/sd/ssh/keys/`.
   - **Bidirectional LittleFS <-> SD CSV sync**: Import or export `hosts.csv`, `wifi.csv`, and `keys/*` via `/sd/ssh/`.
   - **Password visibility toggle**: Press `Tab` in any password or passphrase field to toggle plain-text display vs. masked asterisks.
2. **Net Tools >**
   - **Ping**: Continuous ICMP Echo ping (with TTL and RTT) or TCP port ping (`host:port`) with Tx/Rx/Loss%/Avg stats.
   - **Dig (DNS Lookup)**: UDP/53 DNS query tool supporting `A`, `AAAA`, `CNAME`, `MX`, `TXT`, `NS`, `PTR` records against system DNS or a custom server.
   - **MTR (Traceroute)**: Live hop-by-hop ICMP TTL traceroute showing per-hop IP, loss %, and average RTT.
3. **Voice Rec**
   - Records 16 kHz 16-bit PCM WAV audio via the ES8311 microphone with a live level meter to `/recordings/yyyyMMdd_HHmmss.wav`, with built-in playback (1% volume steps with hold-to-accelerate), deletion, and clean ES8311 codec mute/idle teardown.
4. **Audio Playback**
   - Built-in **1 kHz Test Tone**: a pure 1000 Hz sine wave that works without an SD card, useful for speaker / audio-path debugging.
   - `.mp3` (decoded with `dr_mp3`) / `.wav` playback from `/music/` (kept separate from `/recordings/`), supporting ID3 title/artist display, pause/resume, previous/next track, fine 1% volume adjustment (hold for fast ramp), and repeat mode (`ALL` / `ONE` / `OFF`).
5. **Tools >**
   - **1. Alarm**: Configure up to 6 alarms (`HH:MM`, Daily/Once, custom label, adjustable volume) persisted in LittleFS `/alarms.cfg`, with background trigger + 5-minute snooze.
   - **2. dB Meter**: Real-time ES8311 microphone sound level meter showing dB SPL, Quiet/Moderate/Loud/High level, Min/Avg/Peak stats, rolling bar history, and adjustable calibration offset.
   - **3. Text Editor**: microSD file browser (defaulting to `/notes/`, able to traverse up to `/`) and multi-line text editor (`Fn` arrows, `Ctrl+S` save, unsaved-change prompt).
   - **4. Format SD Card**: Detects microSD card type/capacity, formats to **FAT32** after two-step `Y` -> `Enter` confirmation, and optionally initializes `/ssh`, `/ssh/keys`, `/ssh/logs`, `/recordings`, `/music`, `/notes`, `/totp`, and `/README.md`.
   - **5. TOTP**: RFC 6238 TOTP authenticator (`SHA1`/`SHA256`/`SHA512`, 6–8 digits, 15–300 s) persisted in LittleFS `/totp.cfg`; imports individual or batch `.txt` files from `/sd/totp/` (one TOTP per `.txt`, taking the ASCII-only entry name from the filename) and shows an on-screen incorrect-time warning whenever Wi-Fi is disconnected.
   - **6. Keyboard (USB/BLE)**: Turns Cardputer-Adv into a **USB wired HID keyboard** (TinyUSB composite CDC+HID via `-DARDUINO_USB_MODE=0`) or **Bluetooth LE (BLE HOGP) keyboard** (`Cardputer-Adv KB` via `arduino-esp32` NimBLE `BLEHIDDevice`). Guides the user to connect the USB cable or pair Bluetooth first, confirms before entering full passthrough input mode (mapping `Opt` to Win/Cmd and `Fn` combinations to `Esc`, `F1–F12`, `Delete`, `CapsLock`, `Home/PgUp/End/PgDn/Ins/PrtSc`, and arrow keys), and exits input mode exclusively via **`BtnG0`** (`BtnRst` keeps hardware reset).
6. **Games >**
   - Includes **1. Snake** and **2. Sudoku**.
7. **Settings >**
   - **1. Wi-Fi**: 2.4 GHz scan with RSSI color coding, encryption badges, hidden SSID display (`<bssid>` when unsaved, `*<ssid>` when saved), saved network management (`S`), **DHCP** and **Static IP** (with automatic fallback prompt if DHCP times out), and connection details (`I` / `D` disconnect).
   - **2. Date & Time**: Live clock display with manual date (`YYYY-MM-DD`), time (`HH:MM[:SS]`), and timezone (`UTC-12` to `UTC+14`), custom NTP server, and NTP sync.
   - **3. Bluetooth (BLE)**: Toggle BLE HID advertising on/off on demand, inspect peer address and bond count, disconnect, clear paired bonds, or jump into BLE Keyboard input mode.
8. **USB Serial Console**
   - **Boot-time USB role switching**: Selecting `8.USB Serial` stores an NVS boot flag and reboots into USB Host mode (disabling TinyUSB Device CDC/HID for that boot); exiting Serial Console (`\`` or `BtnG0`) confirms and reboots back to normal Device mode (restoring USB Wired Keyboard and 1200 bps upload auto-reset).
   - **Supported USB-to-serial adapters**: Built on `arduino-esp32` `USBHost` / `USBHostSerial` (TinyUSB Host) with **CDC-ACM**, **FTDI**, **CP210x**, and **CH34x** support (plus up to 2-level USB hubs). Unsupported chips (such as **PL2303**) are detected and reported by `VID:PID`.
   - **Hardware / 5V VBUS power note**: The Cardputer-Adv USB-C port does not source 5 V out onto VBUS. Bus-powered USB-to-RS232/TTL adapters require an **externally powered USB hub** or a **5 V OTG Y-splitter power cable** (self-powered target USB console ports can work directly).
   - **Serial profiles (`/serial.cfg`)**: Create, edit, select, and delete profiles (baud rate `300–3000000`, `5–8` data bits, `N/E/O` parity, `1/2` stop bits, `CR`/`CRLF`/`LF` TX newline, and local echo), pre-seeded with `Generic 9600 8N1` and `Generic 115200 8N1`.
   - **Terminal & Break**: Reuses the VT100 terminal (`Opt+;` / `Opt+.` 120-line local scrollback, `Ctrl+A..Z`), supports sending a **Break** signal via `Fn+B` or the `Fn+\`` / `BtnG0` overlay (native `SEND_BREAK` on CDC-ACM/FTDI/CP210x; 300 bps `0x00` pulse fallback on CH34x), handles hot-unplug without auto-reconnecting, and optionally saves ANSI-stripped logs to `/sd/serial/logs/<profile>/yyyyMMdd_HHmmss.log` (off by default).

## SD Card CSV Templates (`/sd/ssh/`)

Reference templates are provided in [`sd_template/ssh/`](sd_template/ssh/):

- **`/sd/ssh/hosts.csv`**:
  ```csv
  host,user,password,port,key_file,legacy,name,legacy_algos
  192.168.1.10,ubuntu,,22,id_ed25519,0,Home Linux,
  192.168.1.254,admin,secret123,22,,1,Legacy Switch,rsa-2048;ssh-rsa;dh14-sha1;aes-cbc;hmac-sha1
  ```
  Minimal 3-column rows (`host,user,password`) are also accepted (`port=22`, `legacy=0`), and 7-column rows with `legacy=1` migrate cleanly to legacy compatibility defaults.
- **`/sd/ssh/wifi.csv`**:
  ```csv
  ssid,password
  MyOfficeWiFi,your-wifi-password
  GuestOpenNetwork,
  ```
  Extended columns (`ssid,password,hidden,bssid,dhcp,ip,mask,gw,dns`) are also supported for hidden networks and static IP profiles.

## Build & Flash

Requires [PlatformIO Core](https://platformio.org/install/cli) (`pio`). Connect the Cardputer-Adv via USB-C and run:

```bash
# Build firmware
pio run

# Build and flash over USB
pio run -t upload

# Open serial monitor (115200 baud)
pio device monitor
```

If the board does not enter download mode automatically, hold **G0**, press and release **Reset**, then release **G0** before running `pio run -t upload`.

## Origin & Acknowledgements

This project originated from [`moremas/build-with-claude`](https://github.com/moremas/build-with-claude). The M5Stack Cardputer-Adv hardware used during development came from that event, and the Snake game concept and color palette retain inspiration from that project. All firmware code in this repository has been rewritten from scratch in native C++ using PlatformIO.

## License

This repository's own source code is licensed under the **Apache License, Version 2.0** — see [`LICENSE`](LICENSE).

No GPL-licensed code is linked into the firmware. Key upstream open-source components adopted in this project include:

- **MIT**: [`m5stack/M5Cardputer`](https://github.com/m5stack/M5Cardputer), [`m5stack/M5Unified`](https://github.com/m5stack/M5Unified), [`m5stack/M5GFX`](https://github.com/m5stack/M5GFX), [`hathach/tinyusb`](https://github.com/hathach/tinyusb) (USB Device HID & Host CDC/Serial stack)
- **Apache-2.0**: [`espressif/arduino-esp32`](https://github.com/espressif/arduino-esp32) (`USB`/`USBCDC`/`USBHID`, `USBHost`/`USBHostSerial`, `Preferences`, & `BLE`/`BLEHIDDevice`/`BLESecurity`), [`apache/mynewt-nimble`](https://github.com/apache/mynewt-nimble) & [`h2zero/NimBLE-Arduino`](https://github.com/h2zero/NimBLE-Arduino) contributors (BLE HOGP stack)
- **Public Domain / MIT-0**: [`mackron/dr_libs`](https://github.com/mackron/dr_libs) (`dr_mp3`, vendored in `src/third_party/dr_mp3.h`)
- **LGPL-2.1-or-later**: [`ewpa/LibSSH-ESP32`](https://github.com/ewpa/LibSSH-ESP32), [`espressif/arduino-esp32`](https://github.com/espressif/arduino-esp32) core & `USBHIDKeyboard` (originated from [`arduino-libraries/Keyboard`](https://github.com/arduino-libraries/Keyboard))

See [`THIRD-PARTY-LICENSES.md`](THIRD-PARTY-LICENSES.md) for the complete dependency, upstream source, and license details.
