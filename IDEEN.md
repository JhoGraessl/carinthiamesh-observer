# CarinthiaMesh Observer – Ideen & Roadmap

Sammelstelle für Feature-Ideen, Community-Wünsche und geplante Erweiterungen.

---

## 1. OTA-Updates über WLAN (ohne USB-Kabel)
- **Ziel:** Observer-Updates bequem ohne Kabel direkt über das Web-UI einspielen (ideal für bereits montierte Geräte oder Remote-Standorte z. B. bei Verwandten/Bekannten).
- **Technischer Ansatz (ESP32-S3):**
  - Dual-OTA-Partitionen (`app0` / `app1`) sind auf dem 8-MB-Flash bereits vorhanden → sicherer Rollback bei fehlerhaftem Flash möglich.
  - **Web-UI Update-Button:** Observer prüft `api.github.com/repos/.../releases/latest`, zeigt verfügbare Version + Release-Notes an und lädt das passende Board-Binary (`firmware.bin` + optional `littlefs.bin`) per HTTPS/TLS (`Update.h` / `esp_https_ota`) herunter.
  - **Alternativ / Offline-Fallback:** Manueller `.bin`-Upload direkt im Web-UI (ohne Internetzugang nötig).
  - **Wichtig:** `/config.json` (WLAN, MQTT, Ed25519-Keypair, Repeater) muss bei OTA-Updates (auch bei Web-UI/LittleFS-Update) vollständig erhalten bleiben (z. B. Config im RAM/NVS puffern und nach LittleFS-Update zurückschreiben oder Web-UI getrennt aktualisieren).

## 2. Optionales Remote-Management („Observer von Admin verwalten lassen“)
- **Ziel:** Freiwillige Opt-in-Option für Betreiber, die ihren Observer einfach aufstellen und Wartung/Updates zentral an die CarinthiaMesh-Admins abgeben möchten.
- **Mögliche Funktionen (Opt-in, standardmäßig AUS):**
  - Zentraler OTA-Update-Trigger (Admin pusht neue Version gezielt an freigegebene Observer).
  - Remote-Neustart / Health-Check-Trigger / Diagnose-Abruf (`CM_STATS`).
  - Optionales zentrales Config-Update (z. B. wenn sich MQTT-Broker-Adressen oder Repeater-Listen ändern).
- **Sicherheit:**
  - Nur aktiv, wenn der Betreiber es explizit im Web-UI aktiviert.
  - Befehle über dediziertes MQTT-Command-Topic (z. B. `carinthiamesh/admin/<observer_pubkey>/cmd`) und kryptografisch signiert (z. B. Ed25519-Signatur mit hinterlegtem CarinthiaMesh-Admin-Public-Key), sodass niemand Unbefugtes fremde Observer steuern oder fremde Firmware pushen kann.
- **Inspiration:** Bestehende ESP32-Observer-Firmwares mit Remote-OTA/Management-Konzepten prüfen und Best Practices übernehmen.

## 3. Hochgenaue Alpen-Terrain-Kacheln für CoreScope Repeater Planner
- **Ziel:** Genauere Sichtlinien-/Coverage-Berechnungen in Kärnten und im Alpenraum statt Standard-SRTM (das an steilen Graten/Tälern teils 15–30 m daneben liegt).
- **Ansatz:** Hybrid-Mosaic aus **BEV 1 m / 10 m DGM (AT)** + **ARSO LiDAR 1 m (SLO)** + **Copernicus GLO-30 (IT/Fallback)** ins SRTM1-`.hgt.gz`-Format (30 m) für die Kernkacheln (`N46E013`, `N46E014`, `N47E013`, `N47E014`) rendern und lokal im bestehenden Container (ohne eigenes Repo) über `terrain.tileUrl` bereitstellen.

## 4. Gemeinsame GitHub Organization (`github.com/carinthiamesh`)
- ✅ Erledigt (`observer-firmware`, `observer-docker-bridge`, `health-addon`, `carinthiamesh-map-addons`, `carinthiamesh-wiki`).

## 5. CoreScope Benutzerkonten & E-Mail-Benachrichtigungen (Brevo)
- **Ziel:** Community-Mitglieder können eigene Repeater/Nodes beobachten und erhalten automatisch E-Mails bei Offline-/Online-Wechsel oder schwachem Akku (`adaptiveOffline`), Admins zusätzlich bei Observer-Ausfällen; außerdem Channel-Key-Vorschläge per Freigabe.
- **Benötigte Angaben für die Einrichtung in `/opt/corescope-master/config.json` (`userManagement`):**
  1. `brevoApiKey` (`xkeysib-...` aus Brevo → *SMTP & API → API Keys*, 300 Mails/Tag kostenlos)
  2. `fromEmail` (in Brevo verifizierte Absender-Adresse, z. B. `noreply@carinthiamesh.com`)
  3. `adminEmails` (Admin-E-Mail-Adresse(n) für Admin-Rechte auf `map.carinthiamesh.com`)
- **Weitere Einstellungen:** `publicBaseUrl: "https://map.carinthiamesh.com"`, `fromName: "CarinthiaMesh"`, `notifications.enabled: true` + `adaptiveOffline.enabled: true`, `channelProposals.enabled: true`.
