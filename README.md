# Sozo
Analog &amp; Digital data collection and visualization sendiing it over hardware --> MQTT --> Cloude interface

# Mach-Logic-Pro 1.0 — I/O Controller Firmware

Firmware for the **Mach-Logic-Pro 1.0** board (ESP32-S3-WROOM-1U-N8). It reads
**8 analog inputs**, **8 digital inputs** and **8 relay outputs**, and publishes them
to an **MQTT broker** over the link the customer selects: **Ethernet, WiFi or GSM**.

| Stage | Scope | Status |
| --- | --- | --- |
| Stage 1 (`main`, `v0.1.0`) | Read AI / DI / DO, print on the serial monitor | Done, tested on board |
| Stage 2 (`feature/stage2-mqtt`) | Link mode selection + MQTT uplink | WiFi ✔, Ethernet ✔, GSM written but not yet tested |

---

## Contents

1. [System overview](#1-system-overview)
2. [Hardware and pin map](#2-hardware-and-pin-map)
3. [Repository layout](#3-repository-layout)
4. [Firmware architecture](#4-firmware-architecture)
5. [Boot sequence](#5-boot-sequence)
6. [Main loop](#6-main-loop)
7. [Selecting the link mode](#7-selecting-the-link-mode)
8. [Inputs and outputs](#8-inputs-and-outputs)
9. [MQTT topics and payload](#9-mqtt-topics-and-payload)
10. [Getting started](#10-getting-started)
11. [Serial commands](#11-serial-commands)
12. [Testing each link](#12-testing-each-link)
13. [Known hardware issues](#13-known-hardware-issues)
14. [Branches and versions](#14-branches-and-versions)
15. [Roadmap](#15-roadmap)

---

## 1. System overview

```text
  FIELD SIDE                      MACH-LOGIC-PRO 1.0                         CLOUD
 ────────────                ─────────────────────────────              ──────────────

 4-20 mA sensors ──AI1-8──►  MCP3208 ADC ──SPI──┐
                                                │
 24 V signals  ───DI1-8──►  PC817 ─► TCA6408A ──┤
                            optos    (U13)  I2C │      ┌──► W5500 ──── RJ45 ─────┐
                                                ├─ ESP32-S3 ─┤                     │
 Relays        ◄──DO1-8───  TCA6408A (U14) ◄────┤  (firmware)├──► WiFi ── antenna ─┼──► MQTT broker
                                                │      └──► N706 ── LTE ─────────┘     │
 RTC DS3231    ◄─────────── I2C ────────────────┘   (only the selected link runs)     ▼
                                                                                 MQTT Explorer /
 BOOT button (SW2) ──► link mode select     LED1 / LED2 ──► mode indication     dashboard / back-end
 USB-C (CH340G)    ──► serial console + programming
```

---

## 2. Hardware and pin map

| Function | Chip | ESP32-S3 pins |
| --- | --- | --- |
| Analog inputs AI1–AI8 | MCP3208 12-bit ADC (SPI, FSPI bus) | CLK 38, MISO 39, MOSI 40, CS 41 |
| Digital inputs DI1–DI8 | TCA6408A U13 @ 0x20 + PC817 optos | I2C SDA 14, SCL 21, INT 48 |
| Relay outputs DO1–DO8 | TCA6408A U14 @ 0x21 + BC847 drivers | I2C SDA 14, SCL 21 |
| Real-time clock | DS3231M @ 0x68 | I2C SDA 14, SCL 21 |
| Ethernet | W5500 (SPI, HSPI bus) | CLK 15, MISO 7, MOSI 6, CS 16, INT 5, RST 4 |
| GSM / LTE Cat.1 | Neoway N706 (UART1) | TX 2, RX 1, PWRKEY 13, RESET 12 |
| Mode button | SW2 "BOOT" | GPIO 0 (active LOW) |
| Status LEDs | LED1, LED2 (active HIGH) | GPIO 9, GPIO 10 |
| Serial console | CH340G → USB-C | UART0, GPIO 43 / 44 |

**Expander bit order on the PCB** (handled in `config.h`):

```text
DI1 DI2 DI3 DI4 DI5 DI6 DI7 DI8        DO1 DO2 DO3 DO4 DO5 DO6 DO7 DO8
 P7  P6  P5  P4  P3  P2  P1  P0         P4  P5  P6  P7  P0  P1  P2  P3
 (DI inputs are active-LOW: the opto pulls the pin low when 24 V is applied)
```

---

## 3. Repository layout

```text
SOZO/
├── platformio.ini            board, flash size, serial speed, USB CDC off
├── README.md                 this file
├── include/
│   ├── board_pins.h          every GPIO by name
│   ├── config.h              timing, I2C addresses, AI channel table, bit maps
│   ├── mcp3208.h             ADC driver interface
│   ├── tca6408.h             I/O expander driver interface
│   ├── mode_select.h         BOOT button + LED link-mode selection
│   ├── uplink.h              network link + MQTT interface
│   ├── secrets.example.h     template for credentials   (committed)
│   └── secrets.h             real WiFi / MQTT / APN       (NOT committed, .gitignore)
└── src/
    ├── main.cpp              setup, loop, I/O services, reporting, serial commands
    ├── mcp3208.cpp           ADC driver
    ├── tca6408.cpp           I/O expander driver
    ├── mode_select.cpp       mode button, LED patterns, saves mode to flash
    └── uplink.cpp            Ethernet / WiFi / GSM bring-up, MQTT client
```

**Include graph** (arrows = `#include`):

```text
                 ┌──► board_pins.h
                 ├──► config.h
   main.cpp ─────┼──► mcp3208.h  ◄── mcp3208.cpp ──► SPI.h
                 ├──► tca6408.h  ◄── tca6408.cpp ──► Wire.h
                 ├──► mode_select.h ◄── mode_select.cpp ──► Preferences.h (NVS)
                 └──► uplink.h   ◄── uplink.cpp ──► WiFi.h, ETH.h, PPP.h,
                                                    mqtt_client.h, secrets.h
```

---

## 4. Firmware architecture

Three layers. The drivers only move bytes; all behaviour lives in the services.

```text
┌──────────────────────────────────────────────────────────────────────────┐
│  APPLICATION  (main.cpp, mode_select.cpp, uplink.cpp)                     │
│                                                                          │
│  serviceDigitalInputs()  serviceAnalogInputs()  setDO()   rtcRead()      │
│            │                     │                │           │          │
│            └──────────┬──────────┴────────────────┴───────────┘          │
│                       ▼                                                  │
│               ┌───────────────┐   buildTelemetryJson()                   │
│               │ IoSnapshot io │ ─────────────┬──────────────────┐        │
│               └───────────────┘              ▼                  ▼        │
│                                      serviceReport()     uplinkService() │
│                                      (serial table/json) (MQTT publish)  │
├──────────────────────────────────────────────────────────────────────────┤
│  DRIVERS      MCP3208 (SPI)     TCA6408 (I2C)     esp-mqtt, lwIP, TLS    │
├──────────────────────────────────────────────────────────────────────────┤
│  HARDWARE     ADC    DI/DO expanders    RTC    W5500 / WiFi / N706       │
└──────────────────────────────────────────────────────────────────────────┘
```

* `IoSnapshot io` is the single source of truth. Services write it, reports read it.
* Serial JSON and MQTT telemetry are built by the **same** function, so they never differ.
* All three links feed the **same** network stack (lwIP), so one MQTT client serves all of them.

---

## 5. Boot sequence

```text
                 ┌────────────────────────┐
                 │ Power on / reset       │
                 └───────────┬────────────┘
                             ▼
                 ┌────────────────────────┐
                 │ Serial 115200, LEDs off│
                 └───────────┬────────────┘
                             ▼
                 ┌────────────────────────┐
                 │ I2C start + bus scan   │
                 └───────────┬────────────┘
                             ▼
                 ╱ 0x20 and 0x21 both  ╲      no     ┌──────────────────────────┐
                 ╲ answer?             ╱ ──────────► │ CONFLICT MODE            │
                             │ yes                   │ DI read-only, relays off │
                             ▼                       └────────────┬─────────────┘
                 ┌────────────────────────┐                       │
                 │ U13: all inputs        │                       │
                 │ U14: OUTPUT=0 first,   │                       │
                 │      then CONFIG=0     │  (relays stay OFF)    │
                 └───────────┬────────────┘                       │
                             ▼◄───────────────────────────────────┘
                 ┌────────────────────────┐
                 │ MCP3208 on FSPI + check│
                 └───────────┬────────────┘
                             ▼
                 ┌────────────────────────┐
                 │ DS3231 RTC probe       │
                 └───────────┬────────────┘
                             ▼
                 ┌────────────────────────┐
                 │ Read link mode (flash) │   default: ETH
                 └───────────┬────────────┘
                             ▼
                 ┌────────────────────────┐
                 │ uplinkBegin(mode)      │   starts ONLY the selected link
                 └───────────┬────────────┘
                             ▼
                 ┌────────────────────────┐
                 │ loop()                 │
                 └────────────────────────┘
```

---

## 6. Main loop

No `delay()`. Every pass calls each service; each one runs only when its timer is due.

```text
   ┌──────────────────────────────────────────────────────────────────┐
   │                                                                  │
   ▼                                                                  │
 DI INT flag? ──► serviceDigitalInputs()   every 5 ms, or now on INT  │
                         │                                            │
                         ▼                                            │
                  serviceAnalogInputs()    every 100 ms (8 ch x 16)   │
                         │                                            │
                         ▼                                            │
                  serviceReport()          every 1 s  → serial        │
                         │                                            │
                         ▼                                            │
                  serviceSerial()          every pass → commands      │
                         │                                            │
                         ▼                                            │
                  modeSelectService()      BOOT button + LEDs         │
                         │                                            │
                         ▼                                            │
                  uplinkService()          every 10 s → MQTT          │
                         │                 (GSM: 60 s)                │
                         └────────────────────────────────────────────┘

   Each timed service starts with:   if (millis() - last < PERIOD) return;
```

---

## 7. Selecting the link mode

The customer chooses **one** link. Only that link is started; the other two stay off.

### Button and LEDs (test interface)

```text
   press BOOT          press BOOT          press BOOT
 ┌───────────┐       ┌───────────┐       ┌───────────┐
 │ ETHERNET  │ ────► │   WIFI    │ ────► │    GSM    │ ────► back to ETHERNET
 └───────────┘       └───────────┘       └───────────┘
  LED1 steady         LED1 blinking       LED2 steady
  LED2 off            LED2 off            LED1 off

  While choosing, the pattern blinks fast. 3 s after the last press the mode is
  saved to flash and the board restarts on the new link.
```

| Mode | `link_mode` | LED1 | LED2 | Needs |
| --- | --- | --- | --- | --- |
| 1 | `eth` | ON | off | Cable to a router with DHCP |
| 2 | `wifi` | blinking | off | `WIFI_SSID`, `WIFI_PASS` in `secrets.h`, antenna on U.FL |
| 3 | `gsm` | off | ON | Active SIM, LTE antenna, `GSM_APN` in `secrets.h` |

> Do not hold BOOT while powering up or pressing RESET (SW1) — that enters download mode.

### Mode change flow

```text
 BOOT button ──┐
 "mode wifi" ──┼──► save link_mode to flash (NVS) ──► restart ──► uplinkBegin(mode)
 (future UI) ──┘                                                     │
                       ┌─────────────────────┬───────────────────────┼
                       ▼                     ▼                       ▼
                 ETH: W5500 + DHCP    WIFI: station join     GSM: power modem, PPP call
                       │                     │                       │
                       └──────────┬──────────┴───────────────────────┘
                                  ▼
                          got IP address  ──► NTP time sync
                                  ▼
                          MQTT connect (same code for all links)
                                  ▼
                          publish status, info, telemetry
```

### GSM bring-up (N706 over PPP)

```text
 start ──► try AT ──answers──► read ATI, SIM, signal, registration
             │                          │
          no answer                     ▼
             ▼                   registered? ──no (120 s)──► FAILED (debug with "at ...")
      press PWRKEY 1.2 s                │ yes
      wait 10 s, retry (x2)             ▼
                                 PPP data call ──► got IP ──► MQTT
```

---

## 8. Inputs and outputs

### Analog inputs (per channel, every 100 ms)

```text
 4-20 mA ─► 165 Ω shunt ─► MCP3208 x16 ─► average ─► EMA filter ─► volts ─► mA ─► scale ─► status
            (15 + 150 Ω)    (12-bit)                  (α = 0.30)   x3.3/4095  /165   AI_CFG   OK/OPEN/OVER

 Example: 12 mA ─► 1.98 V ─► raw 2457 ─► 12.00 mA ─► 50.0 % (range 0-100 %) ─► OK
```

* `OPEN` = below 3.6 mA (broken wire). `OVER` = ADC saturated (above ~20 mA).
* Channel name, mode (`4_20MA`, `0_20MA`, `VOLTAGE`, `RAW`, `DISABLED`), range and unit are set in `AI_CFG[]` in `config.h`.

### Digital inputs (every 5 ms or on interrupt)

```text
 24 V ─► PC817 ─► U13 port ─► remap DI_BIT[] ─► invert ─┐
                                                         ▼
                     ┌────── same as last read? ── no ──► reset counter
                     │ yes
                     ▼
              differs from stable? ── no ──► nothing to do
                     │ yes
                     ▼
              counter + 1 ── reached 4 (20 ms)? ── yes ──► accept new state
                                                           OFF→ON: pulse count + 1
```

### Relay outputs

* All relays are forced **OFF** at boot (output register written before pins become outputs).
* Switch from the serial console: `do 3 1`, `do 3 0`, `doall 0`.

### Relay test mode (Stage 3)

Each relay follows its digital input, so every relay can be tested with a 24 V signal:

```text
 DI1 ON  ──► DO1 ON          DI1 OFF ──► DO1 OFF
 DI2 ON  ──► DO2 ON          ...
 DI8 ON  ──► DO8 ON          DI8 OFF ──► DO8 OFF

 serial:  [DI] DI1 -> ON  (count 5)  -> DO ON
```

* On by default (`DO_MIRROR_DI_DEFAULT 1` in `config.h`). At boot the relays copy the current DI states.
* `mirror 0` turns it off (relays keep their state, `do` commands work normally); `mirror 1` turns it back on.
* While it is on, a manual `do` command is overridden at the next DI change.

---

## 9. MQTT topics and payload

### Topics

```text
Org_sozo/                    MQTT_PREFIX  (secrets.h)
└── Ficus_GW/                MQTT_GROUP   (secrets.h)
    ├── 98C377A1678C         hardware 1 — telemetry, QoS 1, every 10 s (GSM 60 s)
    └── <MAC of hardware 2>  hardware 2
```

* **One topic per board.** The topic name is the board's MAC address (12 hex digits, no colons), also used as `deviceID` and as the MQTT client ID.
* Subscribe to `Org_sozo/Ficus_GW/+` to receive every board.
* **Online / offline:** there is no separate status topic. The back-end treats a board as offline when no message has
  arrived for 3 publish intervals (30 s; 180 s on GSM). `seq` restarting at 1 means the board rebooted.

### Telemetry message (schema 2)

```json
{
  "schema": 2,
  "location": { "name": "sozo" },
  "deviceID": "A0B1C2A1678C",
  "type": "Ficus-GW",
  "fw": "0.2.0-dev",
  "ip": "192.168.1.44",
  "mac": "A0:B1:C2:A1:67:8C",
  "imei": "",
  "simnumber": "",
  "link": "eth",
  "sigQ": 99,
  "ts": "2026-12-08T08:15:00Z",
  "seq": 3,
  "uptime_s": 3600,
  "modbus": [],
  "Analog": [
    { "ch": "AI1", "mA": 12.00 },
    { "ch": "AI2", "mA": 0.00 }
  ],
  "Digital_in": [
    { "ch": "DI1", "state": 1, "count": 42 },
    { "ch": "DI2", "state": 0, "count": 0 }
  ],
  "Digital_out": [
    { "ch": "DO1", "state": 0 },
    { "ch": "DO2", "state": 0 }
  ]
}
```

`Analog`, `Digital_in` and `Digital_out` always have 8 entries (AI1–AI8, DI1–DI8, DO1–DO8). About 0.9 KB per message.

**Analog carries the loop current (mA) only.** Scaling to engineering units, open-loop / over-range detection and the
raw ADC data are left to the back-end; on the board they are visible in the serial `table` report.

| Field | Type | Meaning |
| --- | --- | --- |
| `schema` | int | Format version. Any change to field names or structure bumps it |
| `location.name` | string | Site name (`DEVICE_LOCATION` in secrets.h) |
| `deviceID` | string | MAC, 12 hex digits; same as in the topic |
| `type` | string | `Ficus-GW` (`DEVICE_TYPE` in secrets.h) |
| `fw` | string | Firmware version |
| `ip` | string | IP address on the active link |
| `mac` | string | MAC address with colons |
| `imei` | string | Modem IMEI — GSM mode only, `""` on Ethernet / WiFi |
| `simnumber` | string | SIM card number (ICCID) — GSM mode only, `""` otherwise |
| `link` | string | `eth`, `wifi` or `gsm` |
| `sigQ` | int | Signal quality 0–31 (GSM CSQ scale; WiFi RSSI mapped onto it). `99` = unknown / Ethernet |
| `ts` | string | **RTC time**, UTC, ISO 8601. `""` if the RTC was never set or lost power |
| `seq` | int | Message counter since boot. A gap = lost message; back to 1 = board restarted |
| `uptime_s` | int | Seconds since boot |
| `modbus` | array | Reserved for RS485 / Modbus readings — empty until that is built |
| `Analog[].ch` | string | Channel name from `AI_CFG[]` in config.h (`AI1` … by default) |
| `Analog[].mA` | number | Loop current in mA, 2 decimals. 4–20 mA range; below ~3.6 mA = open loop / no sensor; full scale is 20.0 mA |
| `Digital_in[].state` | 0 / 1 | 1 = 24 V present on the input |
| `Digital_in[].count` | int | OFF→ON pulses since boot |
| `Digital_out[].state` | 0 / 1 | 1 = relay energised |

### Timestamp (`ts`)

```text
 board online ──► NTP (pool.ntp.org) ──► sets DS3231 RTC in UTC   (at first fix, then every 6 h)
                                                │
 every message ◄── ts read from the RTC ◄───────┘   works offline / right after reboot
```

* The RTC always holds **UTC**. The back-end converts to IST (+05:30) for display.
* To set it by hand: `settime 2026-12-08 08:15:00` (UTC, i.e. IST minus 5:30).
* With no backup battery on the RTC, time is lost at power-off until NTP sets it again; meanwhile `ts` is `""`.

---

## 10. Getting started

### Requirements

* VS Code + PlatformIO, platform `espressif32` with **Arduino core 3.x** (tested on 3.3.12)
* Board: **Espressif ESP32-S3-DevKitC-1-N8 (8 MB QD, No PSRAM)**, framework **Arduino**

### platformio.ini

```ini
[env:esp32-s3-devkitc-1]
platform = espressif32
board = esp32-s3-devkitc-1
framework = arduino

board_upload.flash_size = 8MB
board_build.partitions = default_8MB.csv
upload_speed = 921600
monitor_speed = 115200
monitor_filters = esp32_exception_decoder, time

build_flags =
    -DARDUINO_USB_CDC_ON_BOOT=0     ; Serial -> UART0 -> CH340G -> USB-C
    -DCORE_DEBUG_LEVEL=1
```

### Credentials

```bash
cp include/secrets.example.h include/secrets.h
git check-ignore include/secrets.h        # must print the file name
```

Edit `include/secrets.h`:

```cpp
#define WIFI_SSID    "your-wifi"
#define WIFI_PASS    "your-wifi-password"
#define GSM_APN      "apn-from-sim-provider"
#define GSM_PIN      ""
#define MQTT_URI     "mqtt://<broker-ip>:1883"
#define MQTT_USER    "<user>"
#define MQTT_PASS    "<password>"
#define MQTT_PREFIX  "Org_sozo"
#define MQTT_GROUP   "Ficus_GW"
#define DEVICE_LOCATION "sozo"
#define DEVICE_TYPE  "Ficus-GW"
```

### Build, flash, monitor

```bash
pio run                       # build
pio run -t upload             # flash over USB-C
pio device monitor            # serial console, 115200
```

### Watch the data

```bash
# terminal: every message from every board
mosquitto_sub -h <broker-ip> -p 1883 -u '<user>' -P '<password>' -t 'Org_sozo/Ficus_GW/#' -v
```

Or connect **MQTT Explorer** with the same host, port, user and password (use a unique client ID).

---

## 11. Serial commands

Type in the serial monitor and press Enter.

| Command | Action |
| --- | --- |
| `help` | List commands |
| `table` / `json` | Serial report format |
| `rate <ms>` | Serial report period (100–60000) |
| `do <1-8> <0\|1>` / `doall <0\|1>` | Switch a relay / all relays |
| `mirror <0\|1>` | Relay test mode: DOn follows DIn (default on) |
| `reset` | Clear DI pulse counters |
| `scan` | I2C bus scan (expect 0x20, 0x21, 0x68) |
| `time` / `settime YYYY-MM-DD HH:MM:SS` | Read / set the RTC (UTC) |
| `mode` / `mode <eth\|wifi\|gsm>` | Show / set link mode (restarts) |
| `mqtt` | Link, IP, signal, modem state, MQTT state, sent / failed, topic |
| `at <AT command>` | Send an AT command to the N706 (GSM mode, before data call) |

---

## 12. Testing each link

```text
 ETHERNET (mode eth)                 WIFI (mode wifi)                 GSM (mode gsm)
 ───────────────────                 ────────────────                 ──────────────
 [ETH] W5500 started                 [WIFI] connecting to "..."       [GSM] starting modem ...
 [ETH] cable connected               [WIFI] got IP 192.168.x.x        [GSM] modem answers AT
 [ETH] got IP 192.168.x.x            [MQTT] connected ... over wifi   [GSM] SIM / signal / register
 [MQTT] connected ... over eth                                        [GSM] starting PPP data call
                                                                      [GSM] got IP
                                                                      [MQTT] connected ... over gsm
```

| Symptom | Likely cause |
| --- | --- |
| `W5500 init FAILED` | W5500 hardware: SPI lines, 25 MHz crystal, 3.3 V |
| `cable connected` but no IP | Router not giving DHCP; try another port |
| `[MQTT] connection refused` | Wrong MQTT user / password |
| `[MQTT] error` repeating | Network cannot reach the broker (firewall, wrong IP / port) |
| WiFi weak (below −75 dBm) | Antenna missing on the U.FL connector (1U module has none on board) |
| GSM registered, no IP | Wrong APN or SIM not activated (Airtel M2M SIMs use a special APN) |
| GSM `PPP data call FAILED` | N706 firmware may not support PPP — fall back to its MQTT AT commands |

---

## 13. Known hardware issues

| Issue | Effect | Fix |
| --- | --- | --- |
| Both TCA6408A ADDR pins on a 10k/10k divider (mid-rail) | DI and DO expanders may share one I2C address | U13: remove **R178** (→ 0x20). U14: remove **R212** (→ 0x21). Firmware detects the conflict and disables relays |
| R81–R88 (0 Ω from AI signal to ground) | If fitted, every AI reads 0 | Leave **DNP** for 4–20 mA |
| 165 Ω burden reaches full scale at exactly 20 mA | Cannot see over-range (>21 mA fault signals) | Optional: R73–R80 → 0 Ω (150 Ω), set `AI_SHUNT_OHMS 150` |
| SW1 is wired to ESP_EN | Cannot be read by firmware | Mode selection uses SW2 (BOOT) instead |

---

## 14. Branches and versions

```text
main ─────●──────────────────────────────────────────────●────►  always a working build
        v0.1.0 (Stage 1)                                 ▲ v0.2.0 (merge after GSM test)
          \                                              │
           feature/stage2-mqtt ──●───────●───────●───────┘
                          mode button  WiFi+ETH   GSM
                                      v0.2.0-alpha.1
```

* Work on `feature/stage2-mqtt`; merge into `main` with a pull request once tested on the board.
* Never commit `include/secrets.h`.

---

## 15. Roadmap

| Next | What |
| --- | --- |
| GSM test | Airtel M2M SIM: confirm APN, power-on timing, PPP support on N706 |
| Settings over serial | `set wifi`, `set broker`, `set apn` stored in flash — no rebuild per site |
| Offline buffer | Keep telemetry while the link is down, send when it returns |
| DI events | Publish on every DI change, not only every 10 s |
| Remote commands | `cmd` topic for relays and settings (off by default) |
| Security | TLS (`mqtts://`, port 8883), one broker account per device |
| Customer interface | Final UI for link selection (web page / app / HMI) — to be decided |
