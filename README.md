# CarinthiaMesh Observer

ESP32-S3 Firmware für einen **passiven MeshCore/CoreScope-Observer** kombiniert mit einem **aktiven, stündlichen Repeater-Health-Checker** über fixe 2-Byte-Pfade.

## 1. Überblick

Der CarinthiaMesh Observer empfängt im Dauerbetrieb alle LoRa-Pakete auf der EU868-MeshCore-Frequenz (`869.618 MHz`, BW `62.5 kHz`, SF `8`, CR `8`) und leitet sie im MeshCore-MQTT-Standard an **CoreScope** weiter. Parallel dazu fragt ein nicht-blockierender Scheduler stündlich (oder manuell per Web-UI/API) konfigurierte MeshCore-Repeater direkt über definierte 2-Byte-Hop-Pfade ab und publiziert Status, Telemetrie und Owner-Info per MQTT (`retain = 1`).

## 2. Features

- **Passiver LoRa-RX-Observer & Heartbeat für CoreScope:**
  - ESP-IDF `esp_mqtt_client` mit konfigurierbarem Transport: `tcp` (`mqtt://`), `tls` (`mqtts://`), `ws` (`ws://`), `wss` (`wss://`) inkl. WebSocket-Pfad, Keepalive und optionalem TLS-Skip-Verify.
  - Automatische Ed25519-Keypair-Generierung beim Erststart über den ESP32 Hardware-RNG (`esp_fill_random`).
  - Passiver RX-Observer bleibt während laufender Health-Checks und Wartezeiten vollständig aktiv.
- **Aktive MeshCore-Repeater-Abfragen (Gast- oder Admin-Modus):**
  - `ROUTE_TYPE_DIRECT` mit 2-Byte-Hop-Encoding (`path_len = 0x40 | hop_count`).
  - X25519 Shared Secret + AES-128-ECB + 2-Byte HMAC-SHA256.
  - Vollständiger Ablauf pro Repeater: `ANON_REQ` Login (`0x07`, leer = Gastmodus) → `Status` (`0x01`) → `CayenneLPP Telemetrie` (`0x03`) → `Owner Info` (`0x07`, alle 24h oder bei manuellem Fetch).
  - Automatisches Re-Login bei abgelaufener Session, bis zu 5 Versuche pro Schritt (10s Timeout, 3s Retry-Pause) und strikt sequenzielle Queue mit 2s Airtime-Cooldown zwischen Repeatern.
- **Abgeleitete Metriken:**
  - Berechnung von **TX/RX Duty Cycle (%)** aus Airtime und Uptime.
  - **1S Li-Ion/LiPo Akkustand (%)** über stückweise lineare Interpolation (`3300 mV` bis `4200 mV`).
- **Lokales Webinterface (CarinthiaMesh Dark Theme):**
  - Kein externes CDN, direkt aus LittleFS ausgeliefert; Fallback-AP `CarinthiaMesh-Setup` (`192.168.4.1`) wenn kein WLAN konfiguriert ist oder nach 30s keine Verbindung besteht.
  - 3 Tabs: **Status** (Live-Repeater-Tabelle mit aufklappbaren Details & Manual Fetch), **Live-Log** (50-Einträge-Ringbuffer mit 2s-Polling & Filtern) und **Konfiguration** (inkl. clientseitigem CoreScope-Repeater-Picker).

## 3. Hardware

Zielplattform: **Seeed Studio XIAO ESP32-S3** + **Wio-SX1262** (B2B-Kit, 1.8V TCXO auf DIO3).

| Signal | GPIO | Beschreibung |
| :--- | :---: | :--- |
| `LORA_SCK` | `7` | SPI Clock |
| `LORA_MISO` | `8` | SPI MISO |
| `LORA_MOSI` | `9` | SPI MOSI |
| `LORA_CS` | `41` | SPI Chip Select (NSS) |
| `LORA_RST` | `42` | SX1262 Reset |
| `LORA_BUSY` | `40` | SX1262 Busy |
| `LORA_DIO1` | `39` | SX1262 IRQ (RX Done) |
| `LORA_RF_SW` | `38` | RF-Switch RX Enable (TX via DIO2) |

- **Funkparameter:** `869.618 MHz`, BW `62.5 kHz`, SF `8`, CR `8`, Sync Word `0x12`, Preamble `16`, TX Power `22 dBm`.
- **Serial Monitor:** `115200` Baud über USB-CDC (`ARDUINO_USB_CDC_ON_BOOT=1`).

## 4. Build & Flash (PlatformIO)

```bash
# Firmware kompilieren & flashen
pio run -d firmware -e xiao_esp32s3 -t upload

# LittleFS (Web-UI + optionale lokale config.json) bauen & flashen
pio run -d firmware -e xiao_esp32s3 -t uploadfs

# Mock-Build ohne Funkhardware (DMOCK_LORA=1, 60s Check-Intervall)
pio run -d firmware -e xiao_esp32s3_mock
```

> **Hinweis zur Konfiguration bei `uploadfs`:** `firmware/data/config.json` steht in `.gitignore`. Du kannst [firmware/data/config.example.json](firmware/data/config.example.json) lokal nach `firmware/data/config.json` kopieren und anpassen — so bleibt deine Konfiguration auch beim erneuten `uploadfs` erhalten, ohne dass Zugangsdaten oder Private Keys im Git landen.

## 5. MQTT-Topics & Payload-Beispiele

Die Platzhalter `{IATA}` und `{PUBLIC_KEY}` werden beim Publishen automatisch aus der Konfiguration ersetzt.

- **Status (Heartbeat, alle 5 Min., `retain = 1`):** `meshcore/{IATA}/{PUBLIC_KEY}/status`
  - Felder: `status`, `origin`, `origin_id`, `timestamp` (ISO-8601 UTC), `model`, `firmware_version`, `client_version`, `radio` (`869.618,62.5,8,8`).
- **Packets (LoRa RX, `retain = 0`):** `meshcore/{IATA}/{PUBLIC_KEY}/packets`
  - Felder: `origin`, `origin_id`, `timestamp` (ISO-8601 UTC), `type: "PACKET"`, `direction: "rx"`, `raw` (Hex), `SNR`, `RSSI`.
- **Repeater Health (`retain = 1`):** `carinthiamesh/health/<pubkey>`

```json
{
  "pubkey": "A1B2C3D4E5F6...",
  "name": "OE8XKR-Dobratsch",
  "observer_id": "0123456789ABCDEF...",
  "timestamp": "2026-12-06T17:30:00Z",
  "online": true,
  "rtt_ms": 340,
  "rssi": -82.5,
  "snr": 6.25,
  "status": {
    "batt_mv": 4071,
    "batt_pct": 91,
    "tx_queue_len": 0,
    "noise_floor": -114,
    "last_rssi": -84,
    "last_snr": 5.75,
    "packets_recv": 1420,
    "packets_sent": 980,
    "air_time_s": 1450,
    "rx_air_time_s": 22380,
    "uptime_s": 1209600,
    "sent_flood": 610,
    "sent_direct": 370,
    "recv_flood": 1020,
    "recv_direct": 400,
    "err_events": 0,
    "direct_dups": 4,
    "flood_dups": 19,
    "tx_duty_cycle_pct": 0.12,
    "rx_duty_cycle_pct": 1.85
  },
  "telemetry": {
    "temp_c": 12.4,
    "humidity": 54.5,
    "voltage_v": 4.12,
    "raw_hex": "0167007C01686D0274019C"
  },
  "owner_info": "OE8XKR CarinthiaMesh"
}
```

## 6. Web-API

| Methode | Endpoint | Beschreibung |
| :--- | :--- | :--- |
| `GET` | `/api/status` | Systemstatus, WLAN/MQTT/LoRa-Infos sowie Live-Status & Telemetrie aller Repeater |
| `GET` | `/api/config` | Aktuelle Konfiguration als JSON (`private_key` wird nie ausgeliefert) |
| `POST` | `/api/config` | Konfiguration validieren (inkl. 2-Byte-Hop-Prüfung) und in `/config.json` speichern |
| `GET` | `/api/logs` | Letzte 50 Events aus dem RAM-Ringbuffer (`RX`, `HEALTH`, `MQTT`, `SYS`) |
| `POST` | `/api/health/trigger?pubkey=<hex>` | Sofortigen Health-Check (inkl. Owner Info) für einen einzelnen Repeater starten |
| `POST` | `/api/health/trigger_all` | Alle aktivierten Repeater sequenziell in die Health-Check-Queue legen |
| `POST` | `/api/keygen` | Neues Ed25519-Keypair generieren und speichern |
| `POST` | `/api/reboot` | Verzögerter Neustart des ESP32-S3 |

## 7. Status / Roadmap

- **Aktueller Stand:** Firmware (`v0.1.0-esp32s3`) inklusive CoreScope-Observer, aktivem MeshCore-Repeater-Health-Checker, CayenneLPP-Decoder und Webinterface ist lauffähig.
- **Nächste Schritte:**
  - Produktives Deployment des **WebFlashers** über GitHub Pages (`.github/workflows/build.yml` und `webflasher/` sind bereits vorbereitet).
  - **CoreScope-Health-Addon** zur Visualisierung und Auswertung der `carinthiamesh/health/<pubkey>`-Daten.
