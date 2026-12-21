# Mach-Logic-Pro 1.0 — Ficus-GW I/O Gateway Firmware

Firmware for the **Mach-Logic-Pro 1.0** board (ESP32-S3-WROOM-1U-N8), sold as the **Ficus-GW** gateway.
It reads **8 analog inputs (4-20 mA)**, **8 digital inputs**, drives **8 relays**, polls **Modbus RTU devices on
RS485**, and publishes everything to an **MQTT broker** over the link the customer selects: **Ethernet, WiFi or
GSM (LTE)**. A built-in WiFi access point serves a web page for status and all settings.

| Stage | Scope | Status |
| --- | --- | --- |
| Stage 1 (`v0.1.0`) | Read AI / DI / DO, print on the serial monitor | Done, tested on board |
| Stage 2 (`v0.2.0-alpha.1`) | Link mode selection, MQTT uplink, fixed payload format | Done |
| Stage 3 | Settings in flash, Modbus RTU, access point + web UI, relay test mode | Done, tested on board |
| **`v0.3.0`** (current `main`) | FreeRTOS tasks, configurable Modbus tab, `esp_http_server` web UI, **GSM via the N706's own MQTT client** | Ethernet ✔, WiFi ✔, GSM ✔ (SIM, network, IP, MQTT login on board) |
| `v0.4.0` (`feature/DO-remote-control`) | **Relays controlled from the cloud** (Modbus frame over MQTT + ACK); DI→DO test mirror removed | In development |

The repository is kept on **GitHub** and **mirrored to the company Gitea** with the same branches, tags and
history. `main` is identical on both.

---

## Contents

1. [System overview](#1-system-overview)
2. [Hardware and pin map](#2-hardware-and-pin-map)
3. [Repository layout](#3-repository-layout)
4. [Firmware architecture (FreeRTOS)](#4-firmware-architecture-freertos)
5. [Boot sequence](#5-boot-sequence)
6. [Selecting the link mode](#6-selecting-the-link-mode)
7. [GSM: N706 modem MQTT over AT commands](#7-gsm-n706-modem-mqtt-over-at-commands)
8. [Web page (access point)](#8-web-page-access-point)
9. [Inputs and outputs](#9-inputs-and-outputs)
9b. [Relay control from the cloud](#9b-relay-control-from-the-cloud)
10. [Modbus RTU (RS485)](#10-modbus-rtu-rs485)
11. [MQTT topics and payload](#11-mqtt-topics-and-payload)
12. [Getting started](#12-getting-started)
13. [Serial commands](#13-serial-commands)
14. [Testing each link](#14-testing-each-link)
15. [Known hardware issues](#15-known-hardware-issues)
16. [Repositories, branches and versions](#16-repositories-branches-and-versions)
17. [Roadmap](#17-roadmap)

---

## 1. System overview

```text
  FIELD SIDE                        MACH-LOGIC-PRO 1.0                                    CLOUD
 ────────────                ─────────────────────────────────────                 ──────────────

 4-20 mA sensors ──AI1-8──►  165 Ω shunt ─► MCP3208 ADC ──SPI──┐
                                                               │
 24 V / contacts ──DI1-8──►  PC817 optos ─► TCA6408A U13 ──I2C─┤
                                                               │         ┌─► W5500 ─── RJ45 ──────┐
 Relays (NO/CO) ◄──DO1-8───  BC847 ◄─ TCA6408A U14 ◄─────I2C───┤         │                        │
                                                               ├ ESP32-S3┼─► WiFi ─── antenna ────┼──► MQTT broker
 RTC DS3231M    ◄──────────────────────────────────────────I2C─┤         │                        │     (Org_sozo/...)
                                                               │         └─► N706 ── LTE ─────────┘          │
 Modbus devices ◄──RS485──►  ADM3485 ◄──────────────────UART2──┘          (only the selected link runs)     ▼
                                                                                                        dashboard /
 Phone / laptop ──WiFi──► access point "Ficus-GW-xxxxxx" ──► web page: status, settings, Modbus            back-end
 USB-C (CH340G) ──► serial console + programming        BOOT button + LED1/LED2 ──► link mode (bench use)
```

---

## 2. Hardware and pin map

| Function | Chip | ESP32-S3 pins |
| --- | --- | --- |
| Analog inputs AI1–AI8 | MCP3208 12-bit ADC (SPI, FSPI bus) | CLK 38, MISO 39, MOSI 40, CS 41 |
| Digital inputs DI1–DI8 | TCA6408A U13 @ 0x20 + PC817 optos | I2C SDA 14, SCL 21, INT 48 |
| Relay outputs DO1–DO8 | TCA6408A U14 @ 0x21 + BC847 drivers | I2C SDA 14, SCL 21, INT 47 |
| Real-time clock | DS3231M @ 0x68 | I2C SDA 14, SCL 21 |
| Ethernet | W5500 (SPI, HSPI bus) | CLK 15, MISO 7, MOSI 6, CS 16, INT 5, RST 4 |
| GSM / LTE Cat.1 | Neoway **N706B** on UART1, via U16 TXS0102 level shifter (1.8 V ↔ 3.3 V) | **TX 1, RX 2**, PWRKEY 13, RESET 12 |
| RS485 (Modbus) | ADM3485, UART2 | RX 17, TX 11, DE 18 |
| CAN | SN65HVD231 (not used by the firmware yet) | TX 19, RX 8 |
| Mode button | SW2 "BOOT" | GPIO 0 (active LOW) |
| Status LEDs | LED1, LED2 (active HIGH) | GPIO 9, GPIO 10 |
| Serial console | CH340G → USB-C | UART0, GPIO 43 / 44 |

* **Modem UART pins:** the schematic net names are crossed. GPIO2 is labelled `ESP-UART-TXD` but receives from the
  modem's TXD; GPIO1 is labelled `ESP-UART-RXD` but sends to the modem's RXD. The firmware uses **TX = GPIO1,
  RX = GPIO2** (`board_pins.h`).
* **PWRKEY / RESET** go through NPN transistors (Q13 / Q12): GPIO **HIGH** = key pressed / modem held in reset.
* **Modem LEDs** (driven by the modem itself): **D48** = STATUS (on = modem running), **D47** = NET_STATUS
  (steady = searching / no SIM, blinking = registered on the network).

**Expander bit order on the PCB** (handled in `config.h`):

```text
DI1 DI2 DI3 DI4 DI5 DI6 DI7 DI8        DO1 DO2 DO3 DO4 DO5 DO6 DO7 DO8
 P7  P6  P5  P4  P3  P2  P1  P0         P4  P5  P6  P7  P0  P1  P2  P3
 (DI inputs are active-LOW: the opto pulls the pin low when it conducts)
```

---

## 3. Repository layout

```text
SOZO/
├── platformio.ini            board, flash size, serial speed, USB CDC off, LittleFS
├── README.md                 this file
├── data/                     web pages, uploaded to LittleFS ("Upload Filesystem Image")
│   ├── index.html            Status page
│   ├── settings.html         Settings page (link, WiFi, APN, MQTT, site, passwords)
│   ├── analog.html           Analog tab (per input: enable, min, max, live value and %)
│   ├── modbus.html           Modbus tab (RS485 line + register groups, test read)
│   ├── login.html            login page
│   ├── app.js                all page logic (JSON API calls)
│   └── style.css             look and feel (brand colour: --brand)
├── include/
│   ├── board_pins.h          every GPIO by name
│   ├── config.h              timing, I2C addresses, AI channel table + scaling, bit maps, Modbus defaults
│   ├── mcp3208.h             ADC driver interface
│   ├── tca6408.h             I/O expander driver interface
│   ├── mode_select.h         BOOT button + LED link-mode selection
│   ├── settings.h            settings stored in flash (NVS)
│   ├── ai_cfg.h              analog input settings (enable, min, max) in flash
│   ├── webconfig.h           access point + web server
│   ├── modbus_rtu.h          configurable Modbus RTU master
│   ├── do_cmd.h              relay commands from the cloud (frames, ret codes)
│   ├── uplink.h              network links + MQTT
│   ├── secrets.example.h     template for credentials / first-boot defaults (committed)
│   └── secrets.h             real WiFi / MQTT / APN / passwords        (NOT committed, .gitignore)
└── src/
    ├── main.cpp              setup, FreeRTOS tasks, I/O services, reporting, serial commands
    ├── mcp3208.cpp           ADC driver
    ├── tca6408.cpp           I/O expander driver
    ├── mode_select.cpp       mode button, LED patterns
    ├── settings.cpp          load / save / factory reset of settings
    ├── ai_cfg.cpp            analog input settings: load / save / check
    ├── webconfig.cpp         access point, captive portal, esp_http_server, JSON API, login sessions
    ├── modbus_rtu.cpp        Modbus engine (groups, data types, word orders, test read)
    ├── do_cmd.cpp            cloud relay commands: check frame, queue, switch, read back, ACK
    └── uplink.cpp            Ethernet / WiFi (esp-mqtt) and GSM (N706 AT-command MQTT)
```

---

## 4. Firmware architecture (FreeRTOS)

The work is split into FreeRTOS tasks, so a slow network or web request never delays the I/O.

| Task | Core | Priority | Work |
| --- | --- | --- | --- |
| `io` | 1 | 4 | DI scan + debounce, AI sampling, BOOT button / LEDs |
| `modbus` | 1 | 3 | One Modbus request at a time, every address once per poll interval |
| `loop()` | 1 | 1 | Serial console, serial report, MQTT telemetry (Ethernet / WiFi), cloud relay commands (`do_cmd.cpp`), NTP / RTC, restarts |
| `httpd` | 0 | 2 | Web server (`esp_http_server`): pages + JSON API |
| `gsm` | 0 | 1 | GSM mode only: drives the N706 with AT commands (wake, SIM, network, data, MQTT, publish) |

```text
┌──────────────────────────────────────────────────────────────────────────────────┐
│  TASKS     io ──► IoSnapshot io (ioMtx) ◄── loop / httpd read a copy (ioCopy)     │
│            modbus ──► Modbus results (mbMtx) ◄── payload / web page              │
│            loop ──► buildTelemetryJson() ──┬──► esp-mqtt (ETH / WiFi)             │
│                                            └──► gsm task ──► AT+MQTTPUBS (GSM)    │
├──────────────────────────────────────────────────────────────────────────────────┤
│  DRIVERS   MCP3208 (SPI)   TCA6408 (I2C)   UART2 RS485   esp-mqtt + lwIP   UART1   │
├──────────────────────────────────────────────────────────────────────────────────┤
│  HARDWARE  ADC   DI/DO expanders   RTC   ADM3485   W5500 / WiFi   N706 modem      │
└──────────────────────────────────────────────────────────────────────────────────┘
```

* `IoSnapshot io` is the single source of truth, protected by a recursive mutex (`IoLock`); readers take a copy.
* Serial JSON, MQTT telemetry and the web page all use the **same** data, so they never disagree.
* Ethernet and WiFi share one ESP32 MQTT client (esp-mqtt). **GSM does not use the ESP32's network stack**: the
  modem has its own internet connection and MQTT client (see section 7).

---

## 5. Boot sequence

```text
 Power on / reset
   ▼
 Serial 115200, LEDs off
   ▼
 I2C start + bus scan ── 0x20 and 0x21 both answer? ── no ──► CONFLICT MODE (DI read-only, relays off)
   ▼ yes
 U13 all inputs, U14 OUTPUT=0 then CONFIG=0  (relays stay OFF)
   ▼
 MCP3208 check, DS3231 RTC probe
   ▼
 Load settings from flash (first boot: secrets.h defaults)
   ▼
 Read link mode ──► Modbus begin ──► access point + web server
   ▼
 uplinkBegin(mode)  — starts ONLY the selected link (GSM: starts the gsm task)
   ▼
 Start FreeRTOS tasks: io, modbus  ──►  loop()
```

---

## 6. Selecting the link mode

The customer chooses **one** link. Only that link is started; the other two stay off. The access point and web
page run in every mode.

| Mode | `link_mode` | LED1 | LED2 | Needs |
| --- | --- | --- | --- | --- |
| 1 | `eth` | ON | off | Cable to a router with DHCP |
| 2 | `wifi` | blinking | off | WiFi network + password (web page), antenna on the U.FL connector |
| 3 | `gsm` | off | ON | Active SIM with data, LTE antenna, APN (web page) |

How to change it:

* **Web page** → Settings → Link mode → Save (board restarts) — the normal way once the board is in its enclosure.
* **Serial**: `mode eth` / `mode wifi` / `mode gsm` (restarts).
* **BOOT button** (bench use): each press steps ETH → WIFI → GSM; 3 s after the last press the mode is saved and
  the board restarts.

> Do not hold BOOT while powering up or pressing RESET (SW1) — that enters the ESP32 download mode.

```text
 ETH:  W5500 + DHCP ──┐
 WIFI: station join ──┴──► got IP ──► NTP time sync ──► esp-mqtt connect ──► telemetry every 10 s
 GSM:  gsm task ──► modem gets IP itself ──► AT+MQTTCONN ──► AT+MQTTPUBS telemetry every 60 s
```

---

## 7. GSM: N706 modem MQTT over AT commands

The ESP32 does **not** run TCP/IP or MQTT over GSM. The **N706B has its own internet stack and MQTT client**; the
`gsm` task drives it with AT commands over UART1 (115200 baud).

```text
 1 WAKE      AT at 115200 (15 s), then 4800, 9600, 57600, 38400, 19200, 2400, 230400, 460800, 921600
             │ no answer ──► press PWRKEY 2 s ──► wait up to 30 s ──► try all speeds again
             │ answered at another speed ──► AT+IPR=115200 + AT&W (saved in the modem)
             ▼
             ATE0, AT+CMEE=2, log: ATI, AT+GMR, AT+IPR?, AT+MQTTMUX?, IMEI (AT+CGSN), ICCID (AT+CCID)
 2 NETWORK   AT+CPIN? = READY (60 s; sends the SIM PIN if one is set)
             registered: AT+CEREG? / AT+CGREG? / AT+CREG? = 1 or 5 (120 s), signal from AT+CSQ
 3 DATA      AT+CGDCONT=1,"IP","<APN>" ──► AT+XIIC=1 ──► AT+XIIC? = 1 + IP address (60 s)
 4 MQTT      AT+MQTTCONNPARAM="<deviceID>","<user>","<pass>"
             AT+MQTTCONN="<host>:<port>",1,60      (clean session, keep-alive 60 s)
             AT+MQTTSTATE? = 1
 5 ONLINE    every 60 s: AT+MQTTPUBS=0,1,"<topic>",<length> ──► '>' ──► raw JSON ──► OK
             every 30 s: AT+CSQ + AT+MQTTSTATE?
```

* **PWRKEY is pressed only when the modem does not answer AT** — a 2 s press while it is running switches it off.
* **Lost connection** (`+MQTTDISCONNED`, failed publish or state check): the task checks what was lost (modem /
  registration / data link / MQTT), restarts from that step and waits 5, 10, 20, 40, 60 s between tries.
* `AT+MQTTPUBS` sends the length first and the raw bytes after the `>` prompt, so the JSON's quotes need no escaping.
* TLS (`mqtts://`) is not supported on GSM yet; use `mqtt://`.
* Test sketches that run `AT+IPR=<speed>` + `AT&W` change the modem's speed **permanently**. The firmware finds it
  again at any of the speeds above and sets it back to 115200.

---

## 8. Web page (access point)

Once the board is closed in its enclosure, everything is done from the web page. The board always runs its own
WiFi network while it is powered.

```text
 phone / laptop ──WiFi──► "Ficus-GW-a1678c"  (WPA2, password = AP password)
                              ▼  http://192.168.4.1   (opens by itself on most phones)
                         Login (user admin + admin password)
                              ▼
        ┌─────────────────────┬──────────────────────────────┬──────────────────────┬───────────────────────────────┐
        │ STATUS              │ SETTINGS                     │ ANALOG               │ MODBUS                        │
        │ link, IP, MQTT, time│ link mode ETH / WiFi / GSM   │ per input AI1-AI8:   │ RS485 line: baud, data bits,  │
        │ AI1-8: mA + bar +   │ WiFi network (scan dropdown) │  enable switch,      │   parity, stop bits, poll, tmo│
        │   value (min..max)  │ APN, SIM PIN                 │  min (at 4 mA),      │ register groups: slave ID,    │
        │ DI / relays         │ MQTT URI, user, password     │  max (at 20 mA),     │   type, data type, word order,│
        │ Modbus values       │ location, name               │  live value + %      │   mf, PLC / raw, addresses    │
        │ refresh every 3 s   │ AP password, admin password  │ Save ─► used at once │ Test read (nothing saved)     │
        │                     │ Save ──► restart             │                      │ Save ──► used at once         │
        └─────────────────────┴──────────────────────────────┴──────────────────────┴───────────────────────────────┘
```

* The web server is ESP-IDF **`esp_http_server`** (6 sockets, LRU purge) — pages load in well under a second.
* Password fields are never shown; leave them empty to keep the current value.
* First-boot defaults come from `secrets.h` (`AP_PASS`, `ADMIN_PASS`, WiFi, broker …). **Change both passwords on
  the first visit** — the AP is on whenever the board is powered.
* Pages live in `data/` and must be uploaded separately: PlatformIO → **Build Filesystem Image** → **Upload
  Filesystem Image**. After changing `data/`, upload the filesystem again.

### JSON API (used by `app.js`)

| Method | URL | Purpose |
| --- | --- | --- |
| POST | `/api/login`, `/api/logout` | Session cookie `sid` |
| GET | `/api/status` | Live values incl. scaled AI (`ai`) |
| GET / POST | `/api/settings` | Read (no passwords) / save → restart in 3 s |
| GET | `/api/wifi` | Scan nearby WiFi networks (~2 s, on demand) |
| GET / POST | `/api/modbus` | Read / save Modbus line + groups (used at once, no restart) |
| POST | `/api/modbus/test` | Read the posted groups once (stops after 15 s or 32 addresses), nothing saved |
| GET / POST | `/api/ai` | Read / save the analog inputs: `en1`…`en8`, `min1`…`min8`, `max1`…`max8` (used at once, no restart) |

All APIs except login need a valid session. Unknown pages redirect to the home page (captive portal).

---

## 9. Inputs and outputs

### Analog inputs (every 100 ms)

```text
 4-20 mA ─► 165 Ω shunt ─► MCP3208 ×16 ─► average ─► EMA (α 0.30) ─► volts ─► mA ─► status
            (15 + 150 Ω)   (12-bit)                                  ×3.3/4095  /165   OK / OPEN / OVER

 4 mA = 0.66 V = 819 counts      20 mA = 3.30 V = 4095 counts      1 count ≈ 4.9 µA
```

**Per input, set on the web page "Analog" tab** (saved in flash, used at once, no restart):

| Setting | Meaning |
| --- | --- |
| Enabled | On / off. A switched-off input is not read, not shown and not sent |
| Min | Sensor value at **4 mA**, from the sensor's datasheet |
| Max | Sensor value at **20 mA** |

```text
 count = (mA − 4) / 16 × 100            0 at 4 mA … 100 at 20 mA       ─► Analog tab only (as %)
 value = min + count / 100 × (max − min)  sensor reading in its own unit ─► sent to MQTT as "AIn"

 Example, sensor −50 … 70:   4 mA → count 0   = −50
                            12 mA → count 50  =  10
                            20 mA → count 100 =  70
```

* **MQTT sends the value** (sensor reading in its own unit, 2 decimals, kept within min … max). The Status page shows
  the same value; the Analog tab shows it large with the % of the 4–20 mA range and the current underneath.
* `OPEN` (wire break) = below `AI_OPEN_MA` (3.6 mA) — not sent. `OVER` = ADC saturated at about 20 mA (the 165 Ω shunt
  reaches full scale exactly at 20 mA, so a sensor at 20.0 mA may show "over range"; the value is still max).
* Defaults before anything is saved, and after `factory`: all inputs on, min 0, max 100 (`AI_DEFAULT_*` in `config.h`).
* Serial `ai` lists the settings; `table` shows mA, count and value per input.

### Digital inputs (every 5 ms or on interrupt)

```text
 input ─► PC817 ─► U13 port ─► remap DI_BIT[] ─► invert ─► 4 equal samples (20 ms) ─► new state
                                                                                   OFF→ON: pulse count + 1
```

### Relay outputs

* **Relays keep their state over a power cut** (`DO_RESTORE_AT_BOOT 1` in `config.h`). Every change — cloud
  command, serial `do` / `doall` — is saved in flash (NVS namespace `dostate`, one byte, written only when the
  relays actually changed). At boot the expander's output register is loaded with the saved state *before* the pins
  become outputs, so relays come back ON without a glitch. They are OFF only during the ~1–2 s the ESP32 needs to
  boot (the expander powers up with its pins as inputs).
* Boot log shows `[DO] … relays restored ON: DO1 DO5` or `relays all OFF`; the first telemetry message carries
  the restored `DOn` keys.
* `DO_RESTORE_AT_BOOT 0` = old behaviour: all relays OFF after every power-up / reset. `factory` clears the saved
  state, so the board restarts with all relays OFF.
* In normal use the relays are switched **only from the cloud** (section 9b). Digital inputs are read and reported
  but no longer drive the relays (the Stage 3 DI → DO test mirror was removed).
* Serial, for bench tests: `do 3 1`, `do 3 0`, `doall 0`, or a full cloud command with `cmd …`.

---

## 9b. Relay control from the cloud

```text
 cloud UI ─► database ─► MQTT  <base>/cmd ─► (Ethernet / WiFi / GSM) ─► ESP32-S3
                                                                          │ check JSON, hex, CRC, slave ID,
                                                                          │ function, address, value, age
                                                                          ▼
                                             TCA6408A U14 ◄── one expander write, then read back
                                                                          │
 cloud UI ◄─ database ◄─ MQTT  <base>/cmd/ack ◄─────────────── {"mid":…,"ret":0…7,…}
```

`<base>` = `<prefix>/<MQTT_GROUP>/<deviceID>`, e.g. `Org_sozo/Ficus-GW/98c377a1678c`. The prefix is set on the
Settings page (**Topic prefix**, default `MQTT_PREFIX` from `secrets.h`); the group is fixed (`MQTT_GROUP`).

**Command** (cloud → board, QoS 1, not retained):

```json
{"cmd":"01 05 00 10 FF 00 8D FF","ts":1797400000,"mid":1}
```

| Field | Meaning |
| --- | --- |
| `cmd` | Modbus RTU frame in hex (spaces optional). The board is Modbus slave `CMD_SLAVE_ID` (1) for its own relays |
| `ts` | Unix time (UTC) when the cloud created it. Older than `CMD_MAX_AGE_S` (300 s) → rejected (needs RTC time) |
| `mid` | Message ID, copied into the ACK. A repeated `mid` is not run again; the first ACK is sent again |

**Agreed frame — function 05 (Write Single Coil)**: coil `00 10` … `00 17` = DO1 … DO8
(`CMD_DO_COIL_BASE` = 0x0010), value `FF 00` = ON, `00 00` = OFF.

```text
 01    05    00 10    FF 00    8D FF
 ID    func  coil     value    CRC (low byte first)
 board write  DO1      ON
```

| Relay | ON | OFF |
| --- | --- | --- |
| DO1 | `01 05 00 10 FF 00 8D FF` | `01 05 00 10 00 00 CC 0F` |
| DO2 | `01 05 00 11 FF 00 DC 3F` | `01 05 00 11 00 00 9D CF` |
| DO3 | `01 05 00 12 FF 00 2C 3F` | `01 05 00 12 00 00 6D CF` |
| DO4 | `01 05 00 13 FF 00 7D FF` | `01 05 00 13 00 00 3C 0F` |
| DO5 | `01 05 00 14 FF 00 CC 3E` | `01 05 00 14 00 00 8D CE` |
| DO6 | `01 05 00 15 FF 00 9D FE` | `01 05 00 15 00 00 DC 0E` |
| DO7 | `01 05 00 16 FF 00 6D FE` | `01 05 00 16 00 00 2C 0E` |
| DO8 | `01 05 00 17 FF 00 3C 3E` | `01 05 00 17 00 00 7D CE` |

**Other coil functions** (same coils `00 10` … `00 17`):

| Function | Frame | Example |
| --- | --- | --- |
| 0F Write Multiple Coils | `ID 0F 00 aa 00 qq 01 bb` + CRC (bit 0 of `bb` = coil `aa`) | all ON `01 0F 00 10 00 08 01 FF 7F 16` |
| 01 Read Coils | `ID 01 00 aa 00 qq` + CRC | read all `01 01 00 10 00 08 3C 09` |

All OFF with 0F: `01 0F 00 10 00 08 01 00 3F 56`. Serial `crc <hex>` appends the CRC to any frame.

**Older format, still accepted** — function 06 (Write Single Register), register `00 10` … `00 17`
(`CMD_DO_REG_BASE`), value `00 01` = ON, `00 00` = OFF, e.g. DO1 ON `01 06 00 10 00 01 49 CF`.

**ACK** (board → cloud):

```json
{"mid":1,"ret":0}
```

Only `mid` and `ret` are sent. The Modbus reply frame and the relay states are printed on the serial
monitor (`[CMD]   reply …  DO1-8 […]`); the relay states reach the cloud in the normal telemetry (`DOn` keys).

| `ret` | Meaning on this board |
| --- | --- |
| 0 | Success — relay(s) switched and confirmed by reading the expander back |
| 1 | Payload error — not JSON, `cmd` missing or not hex |
| 2 | Invalid Modbus CRC |
| 3 | RS485 Timeout — not used (this path does not use RS485) |
| 4 | Modbus exception — wrong slave ID, unsupported function, coil / register not 0x10–0x17 or bad value |
| 5 | Hardware error — DO expander did not answer or the read-back differs |
| 6 | Queue full — more than `CMD_QUEUE_LEN` (4) commands waiting |
| 7 | Too old — `ts` older than `CMD_MAX_AGE_S` |

* `resp` = the normal Modbus reply (echo for writes, states for function 01); `DO` = the real relay states after the
  command (bit order DO1 … DO8), so the UI does not have to wait for the next telemetry message.
* `mid`: a number stays a number; anything else (e.g. `"001"`) is returned as a string.
* Commands that arrive while the board is offline are lost (clean MQTT session); the cloud should treat a missing
  ACK as "not done" and send again.

---

## 10. Modbus RTU (RS485)

The board is a **Modbus RTU master** on RS485 (ADM3485, UART2). What to read is set on the **Modbus tab** of the
web page and saved in flash (NVS namespace `mbcfg`), so a new meter or PLC needs no firmware change.

| Setting | Options |
| --- | --- |
| Line | baud, data bits 7/8, parity N/E/O, stop bits 1/2, poll interval, reply timeout |
| Groups | up to **8 groups**, **32 addresses per group**, **64 in total** |
| Per group | slave ID 1–247, register type (0 coil, 1 discrete input, 3 input reg, 4 holding reg), data type (int16, uint16, int32, uint32, float32), word order (ABCD, CDAB, BADC, DCBA), multiplier `mf`, PLC or raw addressing, address list such as `2008, 2026, 2129-2133` |

```text
 every poll interval:  one request at a time, every address once (FreeRTOS "modbus" task)
   ├─ reply OK          ─► value × mf  ─► "2008": 231.5     in the next MQTT message
   ├─ Modbus exception  ─► null                         (register has no value)
   └─ timeout / CRC / not a number ─► "COM-ERROR"       (could not be read)
```

* **Test read** on the web page reads the groups once and shows each value, without saving.
* Defaults (`config.h`, `MB_DEFAULT_*`) match the Elite 300 test meter: ID 1, 9600 8N1, holding registers,
  float32 CDAB, addresses 40100 … 40138.
* Serial: `mb` (settings, readings, errors) and `mbread <id> <reg> <n>` (dump registers in every format — a small
  built-in ModScan for unknown devices).

---

## 11. MQTT topics and payload

### Topic

```text
Org_sozo/                    Topic prefix (Settings page; default MQTT_PREFIX in secrets.h)
└── <MQTT_GROUP>/            MQTT_GROUP   (secrets.h) — agreed value: Ficus-GW
    ├── 98c377a1678c         board 1 — QoS 1, every 10 s (GSM 60 s)
    └── <mac of board 2>     board 2
```

* **One topic per board**, named after its MAC address (12 lowercase hex digits). The same value is the `deviceID`
  and the MQTT client ID.
* Subscribe to `Org_sozo/<MQTT_GROUP>/+` to receive every board. Publish only under `Org_sozo/` on the shared broker.
* **Online / offline:** no separate status topic. A board is offline when no message has arrived for 3 intervals
  (30 s; 180 s on GSM).

### Message (fixed format for the database)

**Only what is being read is sent.** Keys for analog inputs with nothing connected and for digital inputs / relays
that are OFF are left out. Every Modbus address configured on the web page is always sent:

```json
{"location":"Pune","name":"SOZO","deviceID":"98c377a1678c","type":"Ficus-GW",
 "timestamp":1797490675,"ip":"10.109.5.144","mac":"98:c3:77:a1:67:8c",
 "imei":"867730089888444","simnumber":"8991900992665549342F","sigQ":"",
 "modbus":[{"id":1,"40001":null,"40100":230.12,"40102":"COM-ERROR"}],
 "AI1":11.13,"AI3":53.13,"AI6":93.13,"DI4":1,"DO1":1}
```

| Group | Sent | Left out | Missing key means |
| --- | --- | --- | --- |
| `AI1`…`AI8` | Input enabled on the Analog tab and a sensor connected (≥ 3.6 mA) | Input switched off, or no sensor / wire break | No sensor / not used |
| `DI1`…`DI8` | Input ON (`1`) | Input OFF | OFF (0) |
| `DO1`…`DO8` | Relay ON (`1`) | Relay OFF | OFF (0) |
| `modbus` | Whenever Modbus is configured on the web page (every configured address) | No Modbus configured | No Modbus configured |

**Modbus values:**

| Value | Meaning |
| --- | --- |
| number, e.g. `230.12` | Register read OK (× `mf`) |
| `null` | Device answered, but the register has no value (Modbus exception, e.g. illegal address), or not read yet after boot |
| `"COM-ERROR"` | Could not be read: no answer (timeout), CRC / frame error, or the data is not a valid number (wrong data type / word order) |

The AI, DI and DO groups each have a switch in `config.h` (`PAYLOAD_SKIP_OPEN_AI`, `PAYLOAD_SKIP_OFF_DI`,
`PAYLOAD_SKIP_OFF_DO`): set it to `0` to always send all keys of that group again.

The order of the keys that are present is fixed: the header fields, `modbus`, then AI, DI, DO in channel order.
Do not rename or reorder keys without agreeing it with the back-end first. Maximum size `TELEMETRY_MAX` = 3072 bytes.

| Key | Type | Value |
| --- | --- | --- |
| `location`, `name` | string | Site and device name (web page / `secrets.h` defaults) |
| `deviceID` | string | MAC address, 12 lowercase hex digits; same as the topic |
| `type` | string | `Ficus-GW` |
| `timestamp` | int | Unix time in seconds, UTC, from the RTC. `0` = clock not set yet |
| `ip` | string | IP address on the active link (GSM: the modem's IP) |
| `mac` | string | MAC address with colons, lowercase |
| `imei`, `simnumber` | string | Modem IMEI and SIM ICCID in GSM mode, `""` otherwise |
| `sigQ` | string | Placeholder, always `""` for now |
| `modbus` | array | One object per slave ID: `id`, then one key per address **exactly as typed** on the Modbus tab; value, `null` or `"COM-ERROR"` |
| `AI1`…`AI8` | number | **Sensor value** between the input's min (4 mA) and max (20 mA) set on the Analog tab, 2 decimals (only enabled inputs with a sensor) |
| `DI1`…`DI8` | 1 | Present only when the input is ON |
| `DO1`…`DO8` | 1 | Present only when the relay is energised |

### Timestamp

* Ethernet / WiFi: NTP (pool.ntp.org) sets the DS3231 RTC in **UTC** at the first fix, then every 6 h.
* GSM: no NTP yet — the RTC keeps the time (set it once over Ethernet / WiFi or with `settime`).
* The back-end converts UTC to IST (+05:30). `settime 2026-12-08 08:15:00` sets the RTC by hand (UTC).

---

## 12. Getting started

### Requirements

* VS Code + PlatformIO, platform `espressif32` 8.0.0 with **Arduino core 3.x** (tested on 3.3.12)
* Board: **Espressif ESP32-S3-DevKitC-1-N8 (8 MB, no PSRAM)**, framework **Arduino**

### Credentials and first-boot defaults

```bash
cp include/secrets.example.h include/secrets.h
git check-ignore include/secrets.h        # must print the file name
```

Edit `include/secrets.h` (WiFi, APN, broker URI / user / password, `MQTT_PREFIX`, `MQTT_GROUP`, device location /
name / type, `AP_PASS`, `ADMIN_PASS`). These are only **first-boot defaults** — after that, the web page settings
stored in flash are used. `factory` (serial) goes back to these defaults.

> `secrets.h` is never committed. Copy it by hand to every PC that builds the firmware.

### Build and flash (two uploads)

```bash
pio run -t upload             # 1. firmware
pio run -t uploadfs           # 2. web pages in data/ (LittleFS)
pio device monitor            # serial console, 115200
```

In the PlatformIO sidebar: **Upload**, then **Build Filesystem Image** + **Upload Filesystem Image**.

### Watch the data

```bash
mosquitto_sub -h <broker-ip> -p 1883 -u '<user>' -P '<password>' -t 'Org_sozo/#' -v
```

Or **MQTT Explorer** with the same host, port, user and password (use a unique client ID).

---

## 13. Serial commands

Type in the serial monitor and press Enter.

| Command | Action |
| --- | --- |
| `help` | List commands |
| `table` / `json` | Serial report format |
| `rate <ms>` | Serial report period (100–60000); `rate 60000` keeps the log readable while debugging |
| `do <1-8> <0\|1>` / `doall <0\|1>` | Switch a relay / all relays |
| `cmd <frame>` | Run a cloud relay command locally, e.g. `cmd 01 05 00 12 FF 00 2C 3F` (ACK printed and published) |
| `cmd {json}` | Same with the full MQTT message, e.g. `cmd {"cmd":"01 05 00 12 FF 00 2C 3F","mid":7}` |
| `crc <hex>` | Append the Modbus CRC to a frame, e.g. `crc 01 05 00 12 FF 00` |
| `reset` | Clear DI pulse counters |
| `scan` | I2C bus scan (expect 0x20, 0x21, 0x68) |
| `time` / `settime YYYY-MM-DD HH:MM:SS` | Read / set the RTC (UTC) |
| `mode` / `mode <eth\|wifi\|gsm>` | Show / set link mode (restarts) |
| `mqtt` | Link, IP, signal, modem step and speed, MQTT state, sent / failed, telemetry and command topics |
| `at <AT command>` | Send an AT command to the N706 and print the reply (GSM mode), e.g. `at AT+CSQ` |
| `gsmprobe` | Send AT at every speed on both pin orders and print what comes back (GSM mode) |
| `ai` | Analog input settings: enabled, min, max (set on the Analog tab) |
| `mb` | Modbus settings, readings, OK / error count |
| `mbread <id> <reg> <n>` | Read n registers and show them in every format, e.g. `mbread 1 40100 4` |
| `settings` | Stored settings (passwords hidden) and the access point name |
| `factory` | Erase stored settings, Modbus and analog-input config and the saved relay state, back to defaults, restart (relays OFF) |

---

## 14. Testing each link

```text
 ETHERNET (mode eth)              WIFI (mode wifi)                 GSM (mode gsm)
 ───────────────────              ────────────────                 ──────────────
 [ETH] W5500 started              [WIFI] connecting to "..."       [GSM] waking modem (AT at 115200 ...)
 [ETH] cable connected            [WIFI] got IP 192.168.x.x        [GSM] modem answers AT at 115200 baud
 [ETH] got IP 192.168.x.x         [MQTT] connected ... over wifi   [GSM] modem / firmware / IMEI / ICCID
 [MQTT] connected ... over eth                                     [GSM] SIM ready
                                                                   [GSM] registered on network, signal -57 dBm
                                                                   [GSM] got IP 10.x.x.x
                                                                   [GSM] connecting to MQTT ...
                                                                   [MQTT] connected as ... over gsm
```

| Symptom | Likely cause |
| --- | --- |
| `W5500 init FAILED` | W5500 hardware: SPI lines, 25 MHz crystal, 3.3 V |
| `cable connected` but no IP | Router not giving DHCP; try another port |
| `[MQTT] connection refused` | Wrong MQTT user / password |
| WiFi weak (below −75 dBm) | Antenna missing on the U.FL connector (1U module has none on board) |
| `[GSM] modem not answering AT` | Modem saved at an unusual speed (run `gsmprobe`), P3 USB_BOOT jumper fitted, 3V8 supply, PWRKEY |
| `[GSM] SIM not ready` | SIM not seated / inserted while powered (power-cycle), SIM PIN lock on, SIM blocked |
| `[GSM] not registered` | Antenna, coverage, SIM plan (D47 stays steady) |
| `[GSM] data link did not come up` | Wrong APN (phone SIM `airtelgprs.com`, M2M SIM: APN from the provider) or no data plan |
| `[GSM] MQTT connect failed` | Broker address / user / password, broker not reachable from the mobile network |
| `[GSM] publish refused` | Modem firmware without `AT+MQTTPUBS` — check the N706 AT manual |

Always power the board **off** before inserting or removing a SIM.

---

## 15. Known hardware issues

| Issue | Effect | Fix (next board revision) |
| --- | --- | --- |
| Modem UART nets crossed (`ESP-UART-TXD` / `ESP-UART-RXD`) | Labels don't match signal direction | Firmware uses TX = GPIO1, RX = GPIO2; correct the net names |
| Both TCA6408A ADDR pins on a 10k/10k divider (mid-rail) | DI and DO expanders may share one I2C address | U13: remove **R178** (→ 0x20). U14: remove **R212** (→ 0x21). Firmware detects the conflict and disables relays |
| R81–R88 (0 Ω from AI signal to ground) | If fitted, every AI reads 0 | Leave **DNP** for 4–20 mA |
| 165 Ω burden reaches full scale at exactly 20 mA | Over-range (> 20 mA) can't be seen | Optional: R73–R80 → 0 Ω (150 Ω), set `AI_SHUNT_OHMS 150` |
| R97 / R115 fitted on each DI | Opto conducts with the input open (dry-contact style) | Confirm the intended input type |
| ADC reference = 3.3 V rail | Readings follow the rail tolerance | Precision reference in the next revision |
| SW1 is wired to ESP_EN | Cannot be read by firmware | Mode selection uses SW2 (BOOT) |

---

## 16. Repositories, branches and versions

| Where | Role |
| --- | --- |
| GitHub `lurkinlegit/Sozo` | Development repository |
| Company Gitea | Mirror — same branches, tags and commits (`git push --mirror`) |

```text
v0.1.0 ── Stage 1 ── v0.2.0-alpha.1 ── feature/stage2-mqtt ── feature/stage3 ── feature/web-ui
                                                                                     │
                                                       gsm-modem-mqtt ◄──────────────┘
                                                             │
 main ───────────────────────────────────────────────────────●── v0.3.0 (merge, all links working)
```

| Branch / tag | Content |
| --- | --- |
| `main` | Always a working build — currently `v0.3.0` |
| `gsm-modem-mqtt` | GSM via the N706 MQTT client, configurable Modbus, web UI (merged into `main`) |
| `feature/DO-remote-control` | Relay control from the cloud (`v0.4.0`, in development) |
| `feature/web-ui`, `feature/stage3`, `feature/stage2-mqtt` | Earlier stages, all included in `main` |
| `v0.1.0`, `v0.2.0-alpha.1`, `v0.3.0` | Release tags |

Workflow:

* Work on a feature branch; merge into `main` only after testing on the board (firmware **and** filesystem image).
* Push to both remotes: `git push origin <branch>` (GitHub) and `git push gitea <branch>` (Gitea).
* Never commit `include/secrets.h`; check with `git status` before every commit.

---

## 17. Roadmap

| Next | What |
| --- | --- |
| GSM soak test | Long run on the M2M SIM: reconnects, data use, modem restarts |
| Time over GSM | Set the RTC from the modem (`AT+CCLK?`) when there is no NTP |
| `sigQ` | Fill signal quality in the payload (agree the format with the back-end) |
| Offline buffer | Keep telemetry while the link is down, send it when it returns |
| DI events | Publish on every DI change, not only on the interval |
| Relay state after power loss | Decide with the customer: always OFF (now) or restore the last cloud state |
| Security | TLS (`mqtts://`, port 8883), one broker account per device, HTTPS / stronger AP defaults |
| CAN | Driver for the SN65HVD231 port |