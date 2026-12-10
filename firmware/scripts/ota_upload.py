"""PlatformIO post-script + CLI: Firmware per WLAN an die Observer-Web-API (/api/ota/upload) senden.

Nutzung ueber PlatformIO (statt USB):
    pio run -d firmware -e heltec_v3 -t upload --upload-port 192.168.1.50

Ist am Observer ein OTA-Passwort gesetzt, dieses per Umgebungsvariable uebergeben:
    OBSERVER_OTA_PASSWORD=geheim pio run -d firmware -e heltec_v3 -t upload --upload-port 192.168.1.50

Direkt (ohne PlatformIO):
    python3 firmware/scripts/ota_upload.py 192.168.1.50 firmware/.pio/build/heltec_v3/firmware.bin
"""
import getpass
import http.client
import os
import re
import sys
import time

NETWORK_PORT_RE = re.compile(r"^\"?((([0-9]{1,3}\.){3}[0-9]{1,3})|[^\\/:]+\.local|[A-Za-z0-9.-]+\.[A-Za-z]{2,})(:\d+)?\"?$")


def upload(host: str, firmware_path: str) -> int:
    host = host.strip('"')
    port = 80
    if ":" in host:
        host, port_s = host.rsplit(":", 1)
        port = int(port_s)

    data = open(firmware_path, "rb").read()
    if not data or data[0] != 0xE9:
        print(f"[OTA] {firmware_path} ist kein gueltiges ESP32-App-Image (Magic 0xE9 fehlt).", file=sys.stderr)
        return 1

    password = os.environ.get("OBSERVER_OTA_PASSWORD", "")
    for attempt in range(2):
        headers = {
            "Content-Type": "application/octet-stream",
            "Content-Length": str(len(data)),
            "X-OTA-Size": str(len(data)),
        }
        if password:
            headers["X-OTA-Password"] = password

        print(f"[OTA] Sende {os.path.basename(firmware_path)} ({len(data)} B) an http://{host}:{port}/api/ota/upload ...")
        conn = http.client.HTTPConnection(host, port, timeout=120)
        started = time.time()
        try:
            conn.request("POST", "/api/ota/upload", body=data, headers=headers)
            resp = conn.getresponse()
            body = resp.read().decode("utf-8", "replace")
        except OSError as exc:
            print(f"[OTA] Verbindung fehlgeschlagen: {exc}", file=sys.stderr)
            return 1
        finally:
            conn.close()

        if resp.status == 401 and attempt == 0 and not password and sys.stdin.isatty():
            password = getpass.getpass("[OTA] OTA-Passwort des Observers: ")
            continue
        if resp.status != 200:
            print(f"[OTA] Fehler HTTP {resp.status}: {body}", file=sys.stderr)
            return 1
        print(f"[OTA] OK nach {time.time() - started:.1f} s: {body}")
        print("[OTA] Observer startet neu. Das Update wird nach erfolgreichem Start automatisch bestaetigt.")
        return 0
    return 1


def _pio_hook():
    Import("env")  # noqa: F821

    upload_port = env.get("UPLOAD_PORT", "")  # noqa: F821
    if not upload_port or not NETWORK_PORT_RE.match(upload_port):
        return  # normaler USB-Upload

    if set(["uploadfs", "uploadfsota"]) & set(COMMAND_LINE_TARGETS):  # noqa: F821
        sys.stderr.write("[OTA] LittleFS-Upload per WLAN wird nicht unterstuetzt (wuerde /config.json ueberschreiben), bitte USB nutzen.\n")
        env.Exit(1)  # noqa: F821

    env.Replace(  # noqa: F821
        UPLOADER=os.path.join(env.subst("$PROJECT_DIR"), "scripts", "ota_upload.py"),  # noqa: F821
        UPLOADERFLAGS=[],
        UPLOADCMD='"$PYTHONEXE" "$UPLOADER" $UPLOAD_PORT $SOURCE',
    )


if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(__doc__)
        sys.exit(2)
    sys.exit(upload(sys.argv[1], sys.argv[2]))
else:
    _pio_hook()
