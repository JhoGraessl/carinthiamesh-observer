"""PlatformIO pre-build script: bettet firmware/data/index.html gzip-komprimiert in die Firmware ein.

Damit aktualisiert ein OTA-Update (firmware.bin) auch die Web-UI. LittleFS (inkl. /config.json)
bleibt unveraendert und wird von OTA-Updates nicht beruehrt.
"""
import gzip
from pathlib import Path

Import("env")  # noqa: F821  (von PlatformIO/SCons bereitgestellt)

project_dir = Path(env["PROJECT_DIR"])  # noqa: F821
src = project_dir / "data" / "index.html"
out_dir = project_dir / "src" / "generated"
out = out_dir / "web_ui_gz.h"

raw = src.read_bytes()
# mtime=0 -> reproduzierbare Ausgabe (identischer Header bei unveraendertem HTML)
gz = gzip.compress(raw, compresslevel=9, mtime=0)

lines = [
    "#pragma once",
    "// AUTOMATISCH GENERIERT aus firmware/data/index.html durch scripts/embed_web_ui.py - nicht bearbeiten.",
    "#include <Arduino.h>",
    "",
    f"static constexpr size_t WEB_UI_GZ_LEN = {len(gz)};",
    "static const uint8_t WEB_UI_GZ[] PROGMEM = {",
]
for i in range(0, len(gz), 20):
    lines.append("    " + ", ".join(f"0x{b:02x}" for b in gz[i : i + 20]) + ",")
lines.append("};")
content = "\n".join(lines) + "\n"

out_dir.mkdir(parents=True, exist_ok=True)
if not out.exists() or out.read_text() != content:
    out.write_text(content)
    print(f"[WEB-UI] {src.name}: {len(raw)} B -> {len(gz)} B gzip eingebettet ({out.relative_to(project_dir)})")
