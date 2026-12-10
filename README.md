# CarinthiaMesh Observer

ESP32-S3 Firmware für einen **passiven MeshCore/CoreScope-Observer** kombiniert mit einem **aktiven Repeater-Health-Monitor**, **Multi-Broker MQTT-Bridge** und **lokaler Web-UI**.

> **CarinthiaMesh Ökosystem (`github.com/carinthiamesh`):**  
> Dieses Repository (`observer-firmware`) enthält die eigenständige **ESP32-S3 Firmware** (inkl. LittleFS Web-UI, ohne Raspberry Pi / Docker):
> - **Observer-Firmware ([carinthiamesh/observer-firmware](https://github.com/carinthiamesh/observer-firmware)):** Empfängt LoRa-Pakete auf EU868, fragt konfigurierte MeshCore-Repeater periodisch ab und sendet Pakete + Health-Telemetrie per MQTT.
> - **Docker-Bridge ([carinthiamesh/observer-docker-bridge](https://github.com/carinthiamesh/observer-docker-bridge)):** Alternative für bestehende Companion-Nodes über TCP + Docker-Container.
> - **Health-Addon & Web-Flasher ([carinthiamesh/health-addon](https://github.com/carinthiamesh/health-addon)):** Sammelt die MQTT-Health-Daten in SQLite (35 Tage Retention), integriert das Health-Dashboard (24h / 7d / 30d Charts) in **map.carinthiamesh.com** und hostet den Browser-Web-Flasher unter **[map.carinthiamesh.com/flasher](https://map.carinthiamesh.com/flasher)**.

---

## Features

- **Symmetrische Repeater-Abfragen & Session-Erhalt:**
  - `ROUTE_TYPE_DIRECT` mit 2-Byte-Hop-Encoding, X25519 Shared Secret, AES-128-ECB und 2-Byte HMAC-SHA256.
  - Nach `Login OK` wird einmalig `PAYLOAD_TYPE_PATH` (`0x08`) mit gespiegeltem Rückweg gesendet; bestehende Repeater-Sessions bleiben erhalten (erst REQ-Retries vor einem Re-Login).
  - Dynamische, **hop- und RTT-basierte Timeouts** sowie sequenzielle Check-Queue, während der passive LoRa-RX-Observer durchgehend aktiv bleibt.
  - Erfasst Status (`batt_mv`, `batt_pct`, `uptime_s`, `noise_floor`, `tx/rx_duty_cycle_pct`, Flood/Direct-Statistik), CayenneLPP-Telemetrie (`temp_c`, `humidity`, `pressure_hpa`) und Owner-Info.
- **Multi-Broker MQTT:**
  - ESP-IDF `esp_mqtt_client` mit Unterstützung für **TCP (`mqtt://`), TLS (`mqtts://`), WebSockets (`ws://`) und WSS (`wss://`)** inkl. Zertifikatsprüfung.
  - Mehrere parallele Broker mit jeweils eigenem **Broker-IATA-Code** und konfigurierbaren Topics (`meshcore/{IATA}/{PUBLIC_KEY}/...` & `carinthiamesh/health/<pubkey>`).
- **Lokale Web-UI & Config-Management:**
  - Direkt aus der Firmware bzw. LittleFS ausgeliefert (kein externes CDN, CarinthiaMesh Dark-Theme) mit Fallback-AP `CarinthiaMesh-Setup` (`192.168.4.1`).
  - Live-Status, Repeater-Tabelle mit manuellem Health-Trigger, Event-Log-Ringbuffer sowie **Config-Backup & -Restore als JSON** (inkl. Erhalt der generierten Ed25519-Keys).
- **Firmware-Updates per WLAN (OTA, ab v1.1.0):**
  - **Online-Update** direkt aus dem neuesten GitHub-Release (HTTPS, nur veröffentlichte Releases) oder **Datei-Upload** der `.ota`-Datei in der Web-UI, ohne USB-Kabel.
  - **Board-Prüfung** vor dem Flashen: ein Image für ein anderes Board oder das Merged-Image des Web-Flashers wird abgelehnt.
  - **Probebetrieb mit automatischem Rollback:** Die neue Firmware wird erst nach einem stabilen Start bestätigt, sonst kehrt der Observer selbstständig zur vorherigen Version zurück. Die Konfiguration bleibt erhalten.
  - **Optionales OTA-Passwort** (gesalzen gehasht, Sperre bei Falscheingaben); ohne Passwort keine Updates über den offenen Setup-AP.
  - Upload auch direkt aus PlatformIO (`pio run -t upload --upload-port <IP>`).
  - Eingebettete Web-UI: Ein Update bringt die passende Oberfläche gleich mit.
- **OLED-Display (Heltec V3):**
  - 128×64 SSD1306 Statusseiten (System/WLAN/MQTT, LoRa-Statistik, Repeater-Übersicht) umschaltbar per PRG-Button und **einstellbarem OLED-Screensaver-Speed** gegen Einbrennen.

---

## Unterstützte Hardware

Funkparameter (EU868 MeshCore): `869.618 MHz`, BW `62.5 kHz`, SF `8`, CR `8`, Sync Word `0x12`, Preamble `16`, TX Power `22 dBm`.

| Board | PlatformIO Target | Chip / Funk | Ausstattung | Status | OTA-Update (ab v1.1.0) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Heltec WiFi LoRa 32 V3** | `heltec_v3` | ESP32-S3 + SX1262 | 0,96" OLED (SSD1306), PRG-Button, Status-LED, Akku-ADC | ✅ **Getestet** | ⚠️ Vorbereitet / ungetestet |
| **Heltec WiFi LoRa 32 V4** | `heltec_v4` | ESP32-S3 + SX1262 + PA/FEM | 0,96" OLED (SSD1306), externer PA/FEM, PRG-Button, Status-LED, Akku-ADC | ✅ **Getestet** | ✅ Getestet |
| **Heltec Wireless Stick Lite V3** | `heltec_wsl3` | ESP32-S3 + SX1262 | Headless (kompakt), PRG-Button, Status-LED, Akku-ADC | ⚠️ **Vorbereitet / Ungetestet** *(Community-Feedback erwünscht)* | ⚠️ Vorbereitet / ungetestet |
| **LilyGO T3-S3 (SX1262)** | `lilygo_t3s3` | ESP32-S3 + SX1262 | 0,96" OLED (SSD1306), BOOT-Button, Status-LED, Akku-ADC, USB-CDC | ⚠️ **Vorbereitet / Ungetestet** *(Community-Feedback erwünscht)* | ❌ Nicht verfügbar (nur ein App-Slot) |
| **Seeed XIAO ESP32-S3** + Wio-SX1262 | `xiao_esp32s3` | ESP32-S3 + SX1262 | Headless, Status-LED, natives USB-CDC | ⚠️ **Vorbereitet / Ungetestet** *(Community-Feedback erwünscht)* | ⚠️ Vorbereitet / ungetestet |
| **Seeed XIAO ESP32-S3 (Mock)** | `xiao_esp32s3_mock` | ESP32-S3 (ohne Funk) | Entwickler-Target (`MOCK_LORA=1`, 60 s Check-Intervall) | ⚠️ **Vorbereitet / Entwickler-Mock** | – (kein Release-Image) |

---

## Installation

### Empfohlen: Web-Flasher (Browser)

Am einfachsten direkt im Chrome oder Edge über den offiziellen CarinthiaMesh Web-Flasher:

👉 **[https://map.carinthiamesh.com/flasher](https://map.carinthiamesh.com/flasher)**

1. Board per USB-Datenkabel verbinden und im Flasher auswählen.
2. Gewünschtes Release wählen und **„Firmware flashen“** klicken (schreibt das komplette 8-MB-Merged-Image inkl. LittleFS & MD5-Prüfung).
3. Direkt anschließend im Abschnitt **„4. Gerät konfigurieren“** WLAN, Observer-Name, Owner Public Key und MQTT per USB-Serial einrichten (oder ein vorhandenes JSON-Backup einspielen).

### Entwickler-Weg: PlatformIO (CLI)

```powershell
# 1. Firmware kompilieren & auf Heltec V3 flashen
pio run -d firmware -e heltec_v3 -t upload

# 2. LittleFS (Web-UI + optionale lokale config.json) bauen & flashen
pio run -d firmware -e heltec_v3 -t uploadfs

# 3. Seriellen Monitor starten (ohne Reset via --rts 0 --dtr 0)
pio device monitor -d firmware -e heltec_v3 --baud 115200 --rts 0 --dtr 0
```

> **Hinweis zu `uploadfs`:** `firmware/data/config.json` ist in `.gitignore` ausgeschlossen. Kopiere [firmware/data/config.example.json](firmware/data/config.example.json) bei Bedarf lokal nach `firmware/data/config.json`, damit deine Konfiguration bei einem `uploadfs` nicht überschrieben wird.

Für andere Targets einfach `-e heltec_v4`, `-e heltec_wsl3`, `-e lilygo_t3s3` oder `-e xiao_esp32s3` verwenden. Ein reiner Build-Check aller Targets erfolgt mit:

```powershell
pio run -d firmware -e heltec_v3 -e heltec_wsl3 -e heltec_v4 -e lilygo_t3s3 -e xiao_esp32s3 -e xiao_esp32s3_mock
```

### Updates per WLAN (OTA)

📖 **Bebilderte Schritt-für-Schritt-Anleitung (PC & Handy): [docs/ota/anleitung.md](docs/ota/anleitung.md)**

Nach der ersten Installation per USB lassen sich Updates ohne Kabel einspielen. Die Konfiguration (`/config.json`: WLAN, MQTT, Ed25519-Keypair, Repeater) bleibt dabei unveraendert; die Web-UI ist in der Firmware enthalten und wird mitaktualisiert.

- **Online-Update (Web-UI → Konfiguration → Firmware-Update):** *Nach Updates suchen* fragt das neueste Release ab (Standard: GitHub Releases dieses Repos) und installiert das passende Board-Image `carinthiamesh-observer-<env>-<version>.ota` per HTTPS (Endung `.ota`, damit der Web-Flasher es nicht mit dem Merged-Image verwechselt). Es werden nur veroeffentlichte Releases (Tags `v*`) angeboten, keine Commits auf `main`.
- **Datei-Upload (offline):** die `.ota`-Datei aus einem Release oder `firmware.bin` aus dem eigenen Build im selben Abschnitt hochladen. Images fuer ein anderes Board werden abgelehnt.
- **Direkt aus PlatformIO (Entwicklung):**
  ```bash
  pio run -d firmware -e heltec_v3 -t upload --upload-port 192.168.1.50
  # mit gesetztem OTA-Passwort:
  OBSERVER_OTA_PASSWORD=geheim pio run -d firmware -e heltec_v3 -t upload --upload-port 192.168.1.50
  ```
- **Absicherung:** Optionales OTA-Passwort (min. 8 Zeichen, gesalzen gehasht gespeichert). Ohne Passwort ist OTA nur im Heimnetz (STA) moeglich, nie ueber den offenen Setup-AP. Passwort und Update-Quelle sind nur ueber den OTA-Bereich (mit aktuellem Passwort) oder per USB aenderbar, nicht ueber `/api/config`. Vergessenes Passwort per USB zuruecksetzen: `CM_CFG_SET {"ota_password":""}`.
- **Rollback:** Eine neue Firmware startet im Probebetrieb und wird erst nach 60 s stabilem Lauf mit WLAN-Verbindung bestaetigt. Stuerzt sie ab oder kommt innerhalb von 3 Minuten nicht ins WLAN, bootet automatisch wieder die vorherige Version.
  > **Hinweis:** Jeder Neustart in diesem Probebetrieb fuehrt zum Rollback. Boards mit nativem USB (Heltec V4, XIAO, LilyGO) werden beim Oeffnen des seriellen Ports zurueckgesetzt – den Monitor in der ersten Minute nach einem Update nur mit `--rts 0 --dtr 0` oeffnen.
- **Teststand:** OTA ist bisher nur auf dem **Heltec V4** auf Hardware getestet (Online-Update aus dem GitHub-Release v1.1.0, Upload ueber Web-UI und `--upload-port`, Bestaetigung, Rollback, OTA-Passwort). Heltec V3, Wireless Stick Lite V3 und XIAO ESP32-S3 sind vorbereitet (gleiche 8-MB-Partitionierung), aber fuer OTA **ungetestet** – Rueckmeldungen erwuenscht. Im Zweifel bleibt der Web-Flasher der sichere Weg.
- **LilyGO T3-S3:** Nutzt `huge_app.csv` mit nur einem App-Slot. OTA ist dort nicht verfuegbar, Updates weiterhin per USB / Web-Flasher.
- `uploadfs` (LittleFS) ist nur per USB moeglich, da es `/config.json` ueberschreiben wuerde.

---

## Konfiguration & USB-Serial-Protokoll (`115200` Baud)

Neben dem lokalen Webinterface unterstützt die Firmware ein schlankes Zeilen-Protokoll über USB-Serial (`115200` Baud, `\n`-terminiert), das auch vom Web-Flasher genutzt wird:

| Befehl | Funktion |
| :--- | :--- |
| `CM_CFG_GET` | Gibt die aktuelle Konfiguration als JSON zwischen den Markern `CM_CFG_BEGIN` und `CM_CFG_END` aus. |
| `CM_CFG_SET <json>` | Übernimmt die übergebenen JSON-Felder (Teil-Update oder Voll-Restore) und speichert sie persistent in `/config.json`. |
| `CM_REBOOT` | Startet den ESP32-S3 sauber neu. |
| `CM_CFG_SET {"ota_password":"..."}` | Setzt das OTA-Passwort (`""` entfernt es); optional `"ota_url"` fuer eine eigene Update-Quelle. |

- **Backup-Format (`observer-config-<name>.json`):** Enthält alle Geräte-, WLAN-, MQTT-, Repeater- und Display-Einstellungen sowie das Ed25519-Keypair, sodass beim Umzug oder nach einem Full-Erase die Observer-Identität vollständig erhalten bleibt.

---

## MQTT-Topics & Lokale Web-API

### MQTT-Topics
- **Observer Heartbeat** (`retain = 1`, alle 5 Min.): `meshcore/{IATA}/{PUBLIC_KEY}/status`
- **LoRa RX Pakete** (`retain = 0`): `meshcore/{IATA}/{PUBLIC_KEY}/packets`
- **Repeater Health** (`retain = 1`): `carinthiamesh/health/<pubkey>`

### Lokale Web-API
| Methode | Endpoint | Beschreibung |
| :--- | :--- | :--- |
| `GET` | `/api/status` | Systemstatus, WLAN/MQTT/LoRa-Infos sowie Live-Status & Telemetrie aller Repeater |
| `GET` | `/api/config` | Aktuelle Konfiguration als JSON (`private_key` wird im Web-API nicht ausgeliefert) |
| `POST` | `/api/config` | Konfiguration validieren und in `/config.json` speichern |
| `GET` | `/api/logs` | Letzte Events aus dem RAM-Ringbuffer (`RX`, `HEALTH`, `MQTT`, `SYS`) |
| `POST` | `/api/health/trigger?pubkey=<hex>` | Sofortigen Health-Check für einen einzelnen Repeater starten |
| `POST` | `/api/health/trigger_all` | Alle aktivierten Repeater in die Health-Check-Queue legen |
| `POST` | `/api/keygen` | Neues Ed25519-Keypair generieren und speichern |
| `POST` | `/api/reboot` | Verzögerter Neustart des ESP32-S3 |
| `GET` | `/api/ota/status` | OTA-Status: installierte Version, Board, Fortschritt, zuletzt gefundenes Release |
| `POST` | `/api/ota/check` | Neuestes Release von der Update-Quelle abfragen (asynchron, Ergebnis in `/api/ota/status`) |
| `POST` | `/api/ota/install` | Gefundenes Release herunterladen und installieren¹ |
| `POST` | `/api/ota/upload` | Firmware-Image als `application/octet-stream` hochladen und installieren¹ (`X-OTA-Force: 1` ueberspringt die Board-Pruefung) |
| `POST` | `/api/ota/settings` | `{"new_password": "...", "ota_url": "https://..."}` setzen¹ |

¹ Header `X-OTA-Password: <passwort>`, falls ein OTA-Passwort gesetzt ist; ohne Passwort nur im STA-Modus erlaubt.

---

## Änderungen

Alle Versionen und Änderungen: siehe **[CHANGELOG.md](CHANGELOG.md)**.

---

## Lizenz & Mitwirkende

Dieses Projekt steht unter der **[MIT-Lizenz](LICENSE)** (`Copyright (c) 2026 Thomas`).

- **Projektinitiator & Maintainer:** Thomas (`JhoGraessl`)
- **AI-Co-Entwicklung:** Antigravity (Google DeepMind)
