# CDP — Face + Fingerprint Attendance Terminal (ESP32-S3)

A stand-alone attendance terminal: custom 2-layer PCB designed in **KiCad 10** and
**ESP-IDF** firmware that recognises people by **face (on-device AI)** or **fingerprint**,
stamps each check-in with NTP-synchronised time and stores the log on the device.
No server or cloud is needed.

| | |
|---|---|
| MCU | ESP32-S3-WROOM-1 (16 MB flash, 8 MB octal PSRAM) |
| Face | OV2640 camera on a 24-pin FFC, ESP-DL face detection (`MSRMNP_S8_V1`) + recognition (`MFN_S8_V1`), threshold 0.46 |
| Fingerprint | AS608 optical sensor over UART (auto-baud 9600–115200), touch/wake line, up to 162 templates |
| UI | 2.0" ST7789 240 × 320 SPI LCD with live camera preview, 3 buttons + PIR wake through a PCF8574A I²C expander, WS2812B status LED, buzzer |
| Storage | SPIFFS partition (2 MB): face embeddings `face.db`, log `attendance.csv` |
| Time | Wi-Fi + SNTP once at boot, then radio off; clock kept in NVS across resets (UTC+7) |
| Board | 83 × 42 mm, 2 layers, 60 parts, USB-C power and programming (CH340C, auto-reset) |

## Repository layout

```
firmware/                ESP-IDF project (target esp32s3)
  main/                  application code (C / C++)
  components/human_face_recognition/   ESP-DL recognition model (Espressif, MIT)
  partitions.csv         factory app 6 MB + "faces" SPIFFS 2 MB
  sdkconfig.defaults     16 MB flash, octal PSRAM 80 MHz
hardware/                KiCad 10 project
  CDP.kicad_sch / .kicad_pcb / .kicad_pro
  CDP_schematic.pdf      schematic export
  libraries/             project symbols, footprints and 3D models (USB-C, FH12 FFC, CH340C)
  fabrication/           BOM (CSV) and Gerber + drill files
```

## Hardware

```mermaid
flowchart LR
    USB[USB-C<br/>TYPE-C-31-M-12] --> ESD[USBLC6 ESD<br/>+ polyfuse]
    ESD --> CH340[CH340C<br/>USB-UART + auto-reset]
    ESD --> LDO[AMS1117-3.3]
    LDO --> CAMLDO[XC6206 2.8 V / 1.2 V<br/>camera rails]
    CH340 <--> ESP[ESP32-S3-WROOM-1]
    CAMLDO --> CAM[OV2640<br/>FH12 24-pin FFC]
    CAM -- DVP 8-bit --> ESP
    ESP -- SPI --> LCD[ST7789 LCD<br/>J1]
    ESP -- UART --> FP[AS608<br/>J5]
    ESP -- I2C --> PCF[PCF8574A]
    PCF --- BTN[3 buttons J4<br/>PIR J3]
    ESP --> LED[WS2812B]
    ESP --> BZ[Buzzer<br/>SS8050 driver]
```

**Connectors**

| Ref | Function | Pins |
|---|---|---|
| J1 | ST7789 LCD | CS, DC, RST, SDA, SCL, 3V3, GND |
| J3 | PIR sensor | 3V3, OUT, GND |
| J4 | Buttons UP / DOWN / ENTER | GND, BTN_1, BTN_2, BTN_3 |
| J5 | AS608 fingerprint | 3V3, TX, RX, GND, WAKE (touch), 3V3 |
| CAM1 | OV2640 camera | Hirose FH12-24S-0.5SH |
| SW4 / SW5 | EN (reset) / IO0 (boot) | — |

**ESP32-S3 pin map** (from [`firmware/main/board_pins.h`](firmware/main/board_pins.h))

| Function | GPIO |
|---|---|
| I²C SDA / SCL (PCF8574A @ 0x38, INT) | 41 / 40 (INT 39) |
| AS608 TX / RX / touch | 11 / 10 / 12 |
| WS2812B / buzzer | 13 / 14 |
| LCD CS / DC / RST / MOSI / SCLK | 21 / 47 / 38 / 2 / 1 |
| Camera SIOD / SIOC / VSYNC / HREF / PCLK / XCLK | 4 / 5 / 6 / 7 / 8 / 16 |
| Camera D0…D7 | 20, 46, 9, 3, 19, 18, 17, 15 |
| Camera PWDN / RESET | 42 / 48 |

## Firmware

```
app_main.c        board bring-up, UI state machine, AS608 driver (raw packet protocol), main loop
face_engine.cpp   camera JPEG → RGB565, face detection + recognition, enroll / delete / preview
attendance.c      CSV log on SPIFFS, 60 s duplicate guard, history browsing
manual_clock.c    clock restore at boot (last saved time or firmware build time), NVS persistence
wifi_time.c       one-shot Wi-Fi + SNTP sync, then Wi-Fi off to save power
led_status.c      WS2812B status colours (scan / OK / duplicate / error)
```

**Menu:** `FACE` (auto check-in by face) · `FINGER` (check-in by fingerprint) · `MANAGER`
(history, add ID = face + finger with the same number, add face, add finger, clear IDs,
clear history) · `OFF` (display off, wake on button or PIR).

Details worth noting:
- The camera's RGB565 byte order is detected at run time by trying the four orders on the first frame and keeping the one that finds a face.
- "Add ID" enrolls the face first, then the fingerprint with the same ID; if the fingerprint step is cancelled the face is rolled back so both databases stay in sync.
- The AS608 is driven directly with its packet protocol (verify password, capture, img2tz, reg model, store, search, count, delete, empty).
- Attendance is refused while the clock is not valid, so no record is written with a wrong date.

### Build and flash

Tested with **ESP-IDF v6.0.2**. Managed components (`esp32-camera`, `human_face_detect`,
`esp-dl`, `led_strip`) are downloaded by the ESP-IDF component manager on the first build;
`firmware/dependencies.lock` pins the versions that were used.

```bash
cd firmware
cp main/wifi_time_config.h.example main/wifi_time_config.h   # then set SSID / password (2.4 GHz)
idf.py set-target esp32s3
idf.py build
idf.py -p COM5 flash monitor        # use your port; Windows needs the CH340 driver
```

`wifi_time_config.h` is git-ignored. Without it the firmware still builds and runs on its
local clock (no NTP).

## Status and limitations

- Firmware: complete feature set listed above. Build checked on 2026-12-19 with ESP-IDF v6.0.2
  for esp32s3, with and without `wifi_time_config.h`: app image 0x377100 bytes (3.5 MB, 58 % of
  the 6 MB app partition). Changes made for ESP-IDF v6 when publishing: `led_strip` 2.5 → 3.x
  (the old version does not compile on v6), explicit `esp_driver_*` components instead of
  `driver`, portable Python call in the model packing step, optional Wi-Fi config header.
  Not re-tested on the board after these changes.
- The Gerber files in `hardware/fabrication/gerbers` were exported on 2026-07-01; the PCB file
  was edited again until 2026-07-10. **Re-export the Gerbers from `CDP.kicad_pcb` and run DRC
  before ordering boards.**
- The duplicate guard only remembers the last person (same person within 60 s); it is not a
  per-person daily rule.
- Face recognition runs on 320 × 240 frames; accuracy depends on lighting. The threshold (0.46,
  library default 0.50) is set in `face_engine.cpp`.

## Credits

- Course project (CDP). Repository maintained by **Nguyễn Trần Quang**.
- `components/human_face_recognition` comes from [espressif/esp-dl](https://github.com/espressif/esp-dl) (MIT License); only the threshold setter was added.
- Third-party footprints/3D models (HRO TYPE-C-31-M-12, Hirose FH12, CH340C) were imported from the component vendors' libraries.
