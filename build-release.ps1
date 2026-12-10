param(
    [string]$Version = ""
)

$ErrorActionPreference = "Stop"

# Repo-Root ermitteln
$RepoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $RepoRoot

# Version bestimmen (Parameter -> Git-Tag -> Default v0.2.0)
if ([string]::IsNullOrWhiteSpace($Version)) {
    try {
        $gitTag = (& git describe --tags --exact-match 2>$null)
        if ($LASTEXITCODE -eq 0 -and -not [string]::IsNullOrWhiteSpace($gitTag)) {
            $Version = $gitTag.Trim()
        }
    } catch {}
}
if ([string]::IsNullOrWhiteSpace($Version)) {
    $Version = "v0.2.0"
}

# PlatformIO CLI, Python und esptool.py finden
$PioCmd = Get-Command pio -ErrorAction SilentlyContinue
if ($PioCmd) {
    $PioExe = $PioCmd.Source
} else {
    $PioExe = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\pio.exe"
}
if (-not (Test-Path $PioExe)) {
    throw "PlatformIO CLI (pio.exe) nicht gefunden. Bitte PlatformIO installieren."
}

$PioPython = Join-Path $env:USERPROFILE ".platformio\penv\Scripts\python.exe"
if (-not (Test-Path $PioPython)) {
    $pyCmd = Get-Command python -ErrorAction SilentlyContinue
    if (-not $pyCmd) { throw "Python nicht gefunden." }
    $PioPython = $pyCmd.Source
}

$EsptoolPy = Join-Path $env:USERPROFILE ".platformio\packages\tool-esptoolpy\esptool.py"
if (-not (Test-Path $EsptoolPy)) {
    throw "PlatformIO esptool.py nicht gefunden unter: $EsptoolPy"
}

$DistDir = Join-Path $RepoRoot "dist"
if (-not (Test-Path $DistDir)) {
    New-Item -ItemType Directory -Path $DistDir | Out-Null
}
# Alte Binaries aus dist/ entfernen, damit keine veralteten Versionen hochgeladen werden
Remove-Item -Path (Join-Path $DistDir "*.bin") -ErrorAction SilentlyContinue
Write-Host "[INFO] Ordner dist/ bereinigt." -ForegroundColor Cyan

$Envs = @("heltec_v3", "heltec_v4", "heltec_wsl3", "lilygo_t3s3", "xiao_esp32s3")

# Lokale config.json waehrend Release-buildfs temporaer sichern, damit keine Secrets ins Image landen
$LocalConfig = Join-Path $RepoRoot "firmware\data\config.json"
$TempConfig = Join-Path $RepoRoot "firmware\.config.json.release-bak"
$TempMergePy = Join-Path $RepoRoot "firmware\.merge_release.py"
$MovedConfig = $false

$PrevBuildFlags = $env:PLATFORMIO_BUILD_FLAGS

try {
    if (Test-Path $LocalConfig) {
        Write-Host "[INFO] Lokale firmware/data/config.json wird waehrend des Release-Builds temporaer verschoben..." -ForegroundColor Yellow
        Move-Item -Path $LocalConfig -Destination $TempConfig -Force
        $MovedConfig = $true
    }

    $FwFlag = "-DFW_VERSION=\`"$Version\`""
    if ([string]::IsNullOrWhiteSpace($PrevBuildFlags)) {
        $env:PLATFORMIO_BUILD_FLAGS = $FwFlag
    } else {
        $env:PLATFORMIO_BUILD_FLAGS = "$PrevBuildFlags $FwFlag"
    }
    Write-Host "==================================================" -ForegroundColor Cyan
    Write-Host "  CarinthiaMesh Observer Release Build: $Version" -ForegroundColor Cyan
    Write-Host "  PLATFORMIO_BUILD_FLAGS: $($env:PLATFORMIO_BUILD_FLAGS)" -ForegroundColor Cyan
    Write-Host "==================================================" -ForegroundColor Cyan

    foreach ($TargetEnv in $Envs) {
        Write-Host ""
        Write-Host ">>> Baue Environment: $TargetEnv ($Version)" -ForegroundColor Green

        & $PioExe run -d firmware -e $TargetEnv
        if ($LASTEXITCODE -ne 0) { throw "Firmware-Build fehlgeschlagen fuer $TargetEnv" }

        & $PioExe run -d firmware -e $TargetEnv -t buildfs
        if ($LASTEXITCODE -ne 0) { throw "LittleFS-Build fehlgeschlagen fuer $TargetEnv" }

        # Exakte Flash-Images & Offsets ueber idedata + partitions.bin ermitteln und mergen
        $MergeScript = @'
import json
import struct
import subprocess
import sys
from pathlib import Path

pio_exe, esptool_py, pio_env, version, dist_dir = sys.argv[1:6]
build_dir = Path("firmware/.pio/build") / pio_env

# idedata abfragen fuer exakte bootloader/boot_app0/application Pfade und Offsets
raw = subprocess.check_output(
    [pio_exe, "run", "-d", "firmware", "-e", pio_env, "-t", "idedata"],
    text=True,
    stderr=subprocess.STDOUT,
)
ide = None
for line in raw.splitlines():
    line = line.strip()
    if line.startswith("{") and '"extra"' in line:
        ide = json.loads(line)
        break

flash_images = {}
app_off_from_ide = 0x10000
if ide and "extra" in ide:
    for item in ide["extra"].get("flash_images", []):
        flash_images[int(item["offset"], 16)] = Path(item["path"])
    if "application_offset" in ide["extra"]:
        app_off_from_ide = int(ide["extra"]["application_offset"], 16)

# Alle 5 Teile sicher aufloesen
bootloader = flash_images.get(0x0, build_dir / "bootloader.bin")
partitions = flash_images.get(0x8000, build_dir / "partitions.bin")
boot_app0 = flash_images.get(
    0xE000,
    Path.home() / ".platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin",
)
firmware = build_dir / "firmware.bin"
littlefs = build_dir / "littlefs.bin"

for p in (bootloader, partitions, boot_app0, firmware, littlefs):
    if not p.exists():
        raise FileNotFoundError(f"Benoetigte Datei fehlt: {p}")

# Exakte Offsets aus partitions.bin lesen
part_bytes = partitions.read_bytes()
otadata_off = 0xE000
app0_off = app_off_from_ide
littlefs_off = None

for i in range(0, len(part_bytes), 32):
    entry = part_bytes[i:i + 32]
    if len(entry) < 32:
        break
    magic, ptype, subtype, offset, size = struct.unpack("<HBBII", entry[:12])
    if magic != 0x50AA:
        break
    if ptype == 0x01 and subtype == 0x00:
        otadata_off = offset
    elif ptype == 0x00 and subtype in (0x00, 0x10) and app0_off == 0x10000:
        app0_off = offset
    elif ptype == 0x01 and subtype == 0x82:
        littlefs_off = offset

if littlefs_off is None:
    raise RuntimeError("SPIFFS/LittleFS-Partition in partitions.bin nicht gefunden")

flash_mode = "dio"
flash_freq = "80m"
flash_size = "4MB" if pio_env == "lilygo_t3s3" else "8MB"
flash_mb = 4 if flash_size == "4MB" else 8

parts = [
    (0x0, bootloader),
    (0x8000, partitions),
    (otadata_off, boot_app0),
    (app0_off, firmware),
    (littlefs_off, littlefs),
]
parts.sort(key=lambda item: item[0])

# Segment-Ueberschneidungen und Flash-Grenze pruefen
flash_limit = flash_mb * 1024 * 1024
print(f"[FLASH] chip=esp32s3  flash_mode={flash_mode}  flash_freq={flash_freq}  flash_size={flash_size}")
for idx, (off, path) in enumerate(parts):
    sz = path.stat().st_size
    end = off + sz
    print(f"        0x{off:06x}..0x{end:06x} ({sz:>8d} B) : {path.name} -> {path}")
    if end > flash_limit:
        raise RuntimeError(f"Segment {path.name} ueberschreitet {flash_size} Flash-Grenze (end=0x{end:x})")
    if idx + 1 < len(parts):
        next_off, next_path = parts[idx + 1]
        if end > next_off:
            raise RuntimeError(
                f"Segment-Ueberschneidung: {path.name} (0x{off:x}..0x{end:x}) "
                f"ueberlappt {next_path.name} (ab 0x{next_off:x})"
            )

out_bin = Path(dist_dir) / f"carinthiamesh-observer-{pio_env}-{version}.bin"
cmd = [
    sys.executable,
    esptool_py,
    "--chip", "esp32s3",
    "merge_bin",
    "--flash_mode", flash_mode,
    "--flash_freq", flash_freq,
    "--flash_size", flash_size,
    "-o", str(out_bin),
]
for off, path in parts:
    cmd.extend([hex(off), str(path)])

print("[CMD]", " ".join(f'"{c}"' if " " in c else c for c in cmd))
subprocess.run(cmd, check=True)
size_mb = out_bin.stat().st_size / (1024 * 1024)
print(f"[OK] {out_bin} ({out_bin.stat().st_size} Bytes / {size_mb:.2f} MB)")
'@

        [System.IO.File]::WriteAllText($TempMergePy, $MergeScript, [System.Text.UTF8Encoding]::new($false))
        & $PioPython $TempMergePy $PioExe $EsptoolPy $TargetEnv $Version $DistDir
        if ($LASTEXITCODE -ne 0) { throw "merge_bin fehlgeschlagen fuer $TargetEnv" }

        # OTA-Image (nur App) fuer Web-UI-Upload / Online-Update; LilyGO T3-S3 hat keinen 2. App-Slot
        if ($TargetEnv -ne "lilygo_t3s3") {
            $OtaSrc = Join-Path $RepoRoot "firmware\.pio\build\$TargetEnv\firmware.bin"
            Copy-Item -Path $OtaSrc -Destination (Join-Path $DistDir "carinthiamesh-observer-$TargetEnv-$Version.ota") -Force
        }
    }

    Write-Host ""
    Write-Host "Fertige Release-Binaries in dist/:" -ForegroundColor Green
    Get-ChildItem -Path $DistDir -Filter "carinthiamesh-observer-*-$Version.*" | Format-Table Name, Length, LastWriteTime -AutoSize
}
finally {
    $env:PLATFORMIO_BUILD_FLAGS = $PrevBuildFlags
    if (Test-Path $TempMergePy) {
        Remove-Item -Path $TempMergePy -Force -ErrorAction SilentlyContinue
    }
    if ($MovedConfig -and (Test-Path $TempConfig)) {
        Move-Item -Path $TempConfig -Destination $LocalConfig -Force
        Write-Host "[INFO] Lokale firmware/data/config.json wurde wiederhergestellt." -ForegroundColor Yellow
    }
}
