# Changelog

## v1.3.0 (2026-12-12)

### Heltec V4 FEM-Steuerung, LNA-Toggle & TX-Sendeleistung (dBm)
- **Automatische FEM-Erkennung am Heltec V4 (wie MeshCore):** Erkennt beim Booten über den internen Pull-Widerstand an GPIO 2 (`CSD`) automatisch **Heltec V4.2 (`GC1109`)** vs. **Heltec V4.3 (`KCT8103L`)**.
- **LNA-Toggle für kompatible Boards (Standard: Aus / Bypass):** Auf Heltec V4.3 (`KCT8103L`, `CTX = GPIO 5`) lässt sich der RX-LNA live in der Web-UI (*Konfiguration → LoRa Funk & Verstärker*) zwischen **Aus (Bypass)** und **Ein** umschalten. Auf Heltec V4.2 (`GC1109`) wird der erkannte FEM inkl. Hinweis angezeigt, dass die LNA-Umschaltung erst ab HW V4.3 verfügbar ist.
- **Saubere FEM TX/RX/Sleep-Steuerung:** Schaltet `CPS` (`GPIO 46` bei GC1109) bzw. `CTX` (`GPIO 5` bei KCT8103L) vor/nach jedem LoRa-TX sowie im Deep-Sleep sauber um.
- **TX-Sendeleistung (dBm) konfigurierbar:** SX1262-Sendeleistung (`2..22 dBm`, Standard `10 dBm` am Heltec V4 ≈ 22 dBm PA-Ausgangsleistung, `22 dBm` auf übrigen Boards) in `config.json` (`lora_tx_power`) und live in der Web-UI einstellbar (wird ohne Neustart übernommen).

## v1.2.2 (2026-12-12)

### Verbesserungen – Retries, alternative Rückwege & Trace Path
- **Multi-Tag-Matching für alternative/verspätete Rückwege:** Bei Health-Check-Retries werden alle Tags der laufenden Abfrage akzeptiert (`_pendingReqTags`), sodass verspätete Antworten über `FLOOD` oder alternative Rückwege nicht mehr mit `Tag-Mismatch` verworfen werden.
- **Health-Check-Retries wieder auf 5 mit 6 s Abstand:** `HEALTH_MAX_ATTEMPTS = 5`, `HEALTH_LOGIN_MAX_ATTEMPTS = 5`, `HEALTH_RETRY_DELAY_MS = 6000 ms` (mehr Luft für Kanal & Repeater). Fallback-Relogin bei gecachter Session bleibt sauber auf max. 2 Versuche begrenzt.
- **Trace Path Retries (3 Versuche, 4 s Abstand):** `PAYLOAD_TYPE_TRACE` wiederholt bei Timeout automatisch bis zu 3× mit neuem Tag (akzeptiert auch verspätete Antworten vorheriger Versuche) und zeigt den aktuellen Versuch (`Versuch X/3`) live in der Web-UI und über `/api/repeater/trace`.

## v1.2.1 (2026-12-12)

### Bugfixes – Health-Check Sessions & Return-Path ([#7](https://github.com/carinthiamesh/observer-firmware/issues/7), [#8](https://github.com/carinthiamesh/observer-firmware/issues/8))
- **Repeater-Session-Lebensdauer korrigiert (#7):** MeshCore-Repeater (`ClientACL`, 32 Slots) haben kein fixes zeitbasiertes Session-Timeout – Sessions bleiben bis zum Repeater-Reboot bzw. Slot-Verdrängung aktiv. Der Observer prüft jetzt auf **24 h Inaktivität** (`last_activity_ms` statt 6 h ab Login), sodass aktive Sessions dauerhaft erhalten bleiben.
- **Kein unnötiger Neu-Login / weniger LoRa-Airtime (#7):** Request-Retries auf max. **3** begrenzt (`HEALTH_MAX_ATTEMPTS = 3`). Ein Fallback-Neu-Login (max. **2** Versuche) erfolgt nur noch, wenn `Status` mit einer gecachten Session scheitert – niemals nach einem frischen Login und niemals bei `Telemetry`- oder `Owner-Info`-Timeouts.
- **Return-Path (`PAYLOAD_TYPE_PATH`, `0x08`) zuverlässiger & Auto-Re-Sync (#8):** Pre-TX-Wartezeit nach `Login OK` von 350 ms auf **1500 ms** erhöht (vermeidet Kollisionen mit abklingenden Login-Flood-Echos). Falls ein Repeater dennoch per `FLOOD` statt `DIRECT` antwortet, erkennt der Observer das automatisch und synchronisiert `PAYLOAD_TYPE_PATH` sofort nach, sodass Folgeantworten per `DIRECT` zurückkommen.

## v1.2.0 (2026-12-12)

### Repeater Ping / Trace Path (`PAYLOAD_TYPE_TRACE`, `0x09`)
- **MeshCore Trace Path ohne Login/Gast-Passwort:** Repeater können jetzt direkt per MeshCore `PAYLOAD_TYPE_TRACE` (`0x09`, 2-Byte-Hops, Hin- und gespiegelter Rückweg `[Hops..., Ziel, gespiegelte Hops...]`) angepingt werden – ideal um zu prüfen, ob ein Repeater funktechnisch erreichbar ist oder nur das Gast-Passwort deaktiviert hat.
- **Pro-Hop-SNR & RTT:** Jeder durchlaufene Repeater hängt seinen gemessenen SNR (`int8_t / 4.0 dB`) an; die Antwort zeigt RTT, jeden Hop-SNR sowie Rückweg-SNR/RSSI am Observer.
- **Web-UI & API:** Neuer **„Trace“**-Button neben **„Fetch“** in der Status-Tabelle (`POST /api/repeater/trace?pubkey=...` & `GET /api/repeater/trace`) mit Live-Auswertung direkt im Repeater-Detailblock und im Live-Log.
- **USB-Serial:** Neuer Befehl `CM_TRACE <pubkey_oder_prefix>` zum direkten Auslösen eines Trace Path per Serial Monitor.

### Metadaten
- Zentrale `boards.json` als Single Source of Truth für den Board-Teststatus im Web-Flasher (`heltec_v3` & `heltec_v4` als getestet markiert).

## v1.1.0 (2026-12-10)

### OTA-Firmware-Updates über WLAN ([#2](https://github.com/carinthiamesh/observer-firmware/issues/2), [#1](https://github.com/carinthiamesh/observer-firmware/pull/1))
- **Web-UI → Konfiguration → Firmware-Update:**
  - *Nach Updates suchen*: neuestes **getaggtes Release** abfragen (Standard: GitHub Releases dieses Repos, Quelle konfigurierbar) und das passende Board-Image per HTTPS (ESP-IDF-Zertifikatsbundle) installieren.
  - *Datei hochladen*: `.ota` aus einem Release oder `firmware.bin` aus dem eigenen Build (offline, mit Fortschrittsanzeige und automatischem Neuladen nach dem Neustart).
- **Upload per WLAN aus PlatformIO:** `pio run -d firmware -e <env> -t upload --upload-port <IP>` (`firmware/scripts/ota_upload.py`, Passwort via `OBSERVER_OTA_PASSWORD`). USB-Upload unverändert.
- **Automatischer Rollback:** Neue Firmware startet im Probebetrieb und wird nach 60 s stabilem Lauf mit WLAN bestätigt; bei Absturz/Neustart oder ohne WLAN innerhalb von 3 min bootet wieder die vorherige Version. Die Version des verworfenen Updates wird in der Web-UI angezeigt.
- **Prüfungen vor dem Umschalten:** ESP32-Image-Magic, Chip = ESP32-S3, Board-Kennung (`CMOBS-ENV:<env>#VER:<version>#`, verhindert Firmware eines anderen Boards), Prüfsumme über `esp_ota_end`.
- **Absicherung:** Optionales OTA-Passwort (min. 8 Zeichen, gesalzener SHA-256-Hash, Wartezeit nach Fehlversuchen). Ohne Passwort ist OTA nur im Heimnetz (STA) erlaubt, nie über den offenen Setup-AP. Passwort und Update-Quelle sind nicht über `/api/config` änderbar; Reset per USB: `CM_CFG_SET {"ota_password":""}`.
- **Neue API:** `GET /api/ota/status`, `POST /api/ota/check`, `POST /api/ota/install`, `POST /api/ota/upload`, `POST /api/ota/settings`. `/api/config` liefert zusätzlich `ota_url` und `ota_password_set`.
- **Web-UI in der Firmware:** `firmware/data/index.html` wird beim Build gzip-komprimiert eingebettet (`firmware/scripts/embed_web_ui.py`), damit OTA-Updates die passende UI mitbringen. LittleFS und `/config.json` (WLAN, MQTT, Ed25519-Keypair, Repeater) bleiben von OTA unberührt.

### Dokumentation
- Bebilderte Anwender-Anleitung (PC & Handy, 34 Screenshots inkl. Online-Update aus dem Release) unter [`docs/ota/anleitung.md`](docs/ota/anleitung.md), im README verlinkt; auch im Wiki unter wiki.carinthiamesh.com/carinthiamesh-observer/ota.
- README: Heltec V4 in der Hardware-Tabelle als **getestet** markiert (Boot, OLED, LoRa, WLAN/MQTT und OTA auf Hardware geprüft).
- README: OTA-Funktionen in der Feature-Liste ergänzt.

### Release & Build
- Release-Workflow und `build-release.ps1` erzeugen zusätzlich `carinthiamesh-observer-<env>-<tag>.ota` pro Board (außer LilyGO T3-S3). Bewusst **nicht `.bin`**, damit der Web-Flasher weiterhin ausschließlich die Merged-Images auswählt.

### Unverändert
- Alle Board-Targets und Partitionstabellen. **LilyGO T3-S3** bleibt bei `huge_app.csv` (ein App-Slot) → kein OTA, Updates weiter per USB / Web-Flasher.
- Merged-Image-Layout, Web-Flasher-Kompatibilität, USB-Serial-Protokoll, bestehende API-Endpunkte.

### Upgrade-Hinweis
Geräte mit v1.0.x brauchen **einmalig** den Web-Flasher (vorher Config exportieren, danach wieder einspielen). Ab v1.1.0 laufen Updates per WLAN.

### Getestet
- **OTA nur auf dem Heltec V4 auf Hardware getestet** (erstmals auf Hardware überhaupt): Boot, OLED, SX1262/LoRa-Empfang, WLAN/NTP/MQTT, Online-Update direkt aus dem veröffentlichten GitHub-Release v1.1.0 (3× erfolgreich inkl. Bestätigung), OTA-Upload über die Web-UI (echter Browser) und per `--upload-port`, Bestätigung nach Probebetrieb, Rollback inkl. Versionsanzeige, OTA-Passwort (401 ohne/falsch, 429-Backoff).
- **Heltec V3, Wireless Stick Lite V3, XIAO ESP32-S3:** OTA vorbereitet, aber **ungetestet** (Feedback erwünscht).
- Offen (vorbestehend, nicht OTA): V4-Akkuanzeige bleibt beim Laden bei ~3550 mV / 7 %.
- Alle 6 PlatformIO-Targets bauen; Merged-Images mit unverändertem Layout.

## v1.0.2 (2026-12-10)
- PWM-Status-LED: verbesserte Fade-Kurve und Peak-Hold bei schnellen Pulsen.

## v1.0.1 (2026-12-10)
- Heltec V4: USB-CDC-Serial aktiviert (`ARDUINO_USB_MODE=1`, `ARDUINO_USB_CDC_ON_BOOT=1`), damit Serial-Ausgaben und `CM_CFG_*`-Befehle im Web-Flasher funktionieren.
- Setup-AP: robusteres Laden der Config (`no-store`, Retries); CoreScope-Repeater werden im AP-Modus nicht automatisch geladen.
- Web-UI: Feld *Owner Public Key* entfernt (Backend rückwärtskompatibel), Willkommens- & Hilfe-Popup.

## v1.0.0 (2026-12-10)
- Stabiles Release mit automatischem GitHub-Actions-Build- & Release-Workflow für alle ESP32-S3-Targets (Heltec V3/V4/WSL3, LilyGO T3-S3, XIAO).
