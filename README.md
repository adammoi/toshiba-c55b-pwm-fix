# Toshiba Satellite C55-B Hardware PWM Backlight Fix

[![Language: English](https://img.shields.io/badge/lang-English-blue.svg)](README.md)
[![Language: Bahasa Indonesia](https://img.shields.io/badge/lang-Bahasa%20Indonesia-red.svg)](README.id.md)
[![License: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

True hardware LED PWM dimming below Windows `0%` on the **Toshiba Satellite C55-B** (Compal `ZSWAA` / `LA-B301P`, Intel Haswell-ULT HD Graphics 4400) — **zero flicker, zero background processes, 0% idle CPU, and zero patching of `igdkmd64.sys`**.

> **Result:** Drops minimum hardware backlight PWM at Windows `0%` from **`507 / 937` (`54.11%`)** down to **`3 / 937` (`0.32%`)** natively inside Intel's signed display driver (`igdkmd64.sys`), with a smooth perceptual gamma `2.0` curve across `0%..100%`.

---

## Root Cause (Reverse Engineering Summary)

On the Toshiba Satellite C55-B (`BIOS 1.30`, `igdkmd64.sys` `20.19.15.5171`), Windows `0%` brightness is still painfully bright in dark rooms because:

1. **BIOS OpRegion `BCLM` table clamp:** Toshiba's BIOS populates Intel IGD OpRegion Mailbox 3 `BCLM` (`ASLS + 0x31C`) with `[0% -> 138/255] [1% -> 139/255]`, mapping Windows `0%` to **`138 / 255 = 54.11%`** (`507 / 937` ticks on the `200 Hz` PCH PWM register `0xC8254`).
2. **Driver minimum clamp (`[blc + 0x34]`):** `igdkmd64.sys` enforces a VBT minimum brightness clamp after `BCLM` interpolation. No user-mode API (`WmiMonitorBrightnessMethods`, `D3DKMTEscape`, `igfxDH.dll`, or eDP DPCD) can bypass it.
3. **ACPI `AINT` omits `PFMB`:** Toshiba's `SaSsdt` `AINT` method does not expose ASLE Callback #8 (`PFMB`), even though `igdkmd64.sys` actively supports it (`TCHE` bit 3 = `1`).

### How This Fix Works

Instead of fighting `igdkmd64.sys` with a polling loop or patching signed kernel drivers, **`c55b_pwm.sys`** uses Intel's **documented IGD OpRegion Mailbox 3 protocol**:

1. Dynamically locates PCI `00:02.0` (`VID 0x8086`, `DID 0x0A16`), maps `ASLS` (verified against the exact `"IntelGraphicsMem"` signature), and writes a perceptual gamma `2.0` curve into **`BCLM`** (`0% -> 1/255` through `100% -> 255/255`).
2. Writes `PFMB = 0x00000101` (Min Brightness Valid = `1`, Min = `1/255`) + `ASLC = 0x08` and raises the official Intel **`ASLE`** interrupt (`PCI 00:02.0` offset `0xE4 = 1`).
3. `igdkmd64.sys` processes the official ASLE callback, updates its own minimum clamp to `1/255`, and natively drives **`0xC8254`** from **`3 / 937` (`0.32%`)** up to **`937 / 937` (`100%`)** with **zero flicker** and **no background daemon required**.

---

## Requirements & Compatibility

| Requirement | Details |
|---|---|
| **GPU (Strict Hardware Guard)** | **Intel Haswell-ULT HD Graphics 4400** (`PCI\VEN_8086&DEV_0A16`, e.g. Core i3-4005U / i3-4010U / i5-4200U / i5-4210U / i7-4500U / i7-4510U).<br>**Not supported:** Bay Trail Celeron/Pentium N2830/N3540 C55-B variants (`DEV_0F31`). |
| **OS** | Windows 10 / Windows 11 **64-bit (x64)** |
| **BIOS / Panel Versions** | Works across **any LCD panel** and **any BIOS version** on `DEV_0A16` that provides Intel IGD OpRegion (`"IntelGraphicsMem"`, `TCHE` bit 3 `PFMB_EN=1`) and PCH PWM (`0xC8250` / `0xC8254`). All addresses (`BAR0`, `ASLS`, `Period`, `BCLM`) are discovered dynamically at runtime. |
| **Secure Boot** | Must be **OFF** in BIOS/UEFI (required by Windows for Test Signing Mode). |
| **Dependencies** | **None** for prebuilt Release binaries (uses built-in Windows PowerShell & .NET Framework 4.x). Building from source requires [`llvm-mingw`](https://github.com/mstorsjo/llvm-mingw/releases) (`ucrt-x86_64`). |

---

## Safety & Security Architecture

This driver is strictly **not a BYOVD** and is designed so it cannot brick Windows or trap the screen in a black state:

- **Zero arbitrary memory/MMIO/PCI access:** Hardcoded to `PCI 00:02.0` (`VID 0x8086`, `DID 0x0A16`, `BaseClass 0x03`, 4 MB-aligned `BAR0`). Maps only the single 4 KB PWM page (`BAR0 + 0xC8000`) and the signature-verified `"IntelGraphicsMem"` OpRegion.
- **No black-screen trap:** Rejects `0` ticks (`MinByte >= 1`, `Duty >= 1`), preserves upper 16-bit PWM period, skips writes when the display is off or in PCI D3 (`CTL1`/`CTL2 == 0xFFFFFFFF` or `PWM Enable == 0`), and provides a kernel deadman auto-revert timer (`KTIMER` + `KDPC`) for manual `preview` tests.
- **Admin/SYSTEM-only device:** Enforced in `IRP_MJ_CREATE` via `SeTokenIsAdmin()`.
- **Manual-start only (`start= demand`):** Installed in `C:\ProgramData\C55BPwm\` (never touches `C:\Windows\System32\drivers`). Safe Mode and normal boot remain 100% unaffected.
- **Reversible in one command:** `DriverUnload` and `scripts\rollback_all.ps1` cleanly restore original BIOS `BCLM`, remove the Scheduled Task, uninstall the service, delete the local test certificate, and turn Test Signing Mode back off.

---

## Installation (Quick Start)

Download the latest release archive from **[Releases](../../releases)** and extract it (or build from source below). Open **PowerShell as Administrator** inside the extracted folder:

### 1. Enable Test Signing & Sign the Driver Locally
Creates a System Restore Point, backs up BCD (`bcd_backup.bak`), generates a local self-signed certificate (`CN=C55B-PWM Local Test Driver`), signs `driver\c55b_pwm.sys`, and enables Test Signing Mode:

```powershell
powershell -ExecutionPolicy Bypass -File ".\scripts\setup_testsigning.ps1"
```

**Reboot Windows** so Test Signing Mode takes effect.

### 2. Load the Driver & Test Native Zero-Flicker Mode
After rebooting, open **PowerShell as Administrator**:

```powershell
# Load manual-start driver (C55BPwm) and inspect PWM + OpRegion status
powershell -ExecutionPolicy Bypass -File ".\scripts\load_driver.ps1"

# Apply native Intel OpRegion gamma 2.0 curve (0% -> 3/937 [0.32%], 100% -> 937/937)
.\cli\c55b-pwm.exe native
```

Test your brightness keys (`0% <-> 10% <-> 100%`). Transitions should be completely flicker-free with zero background processes running.

### 3. Install One-Shot Auto-Start (Optional, Recommended)
Registers a `SYSTEM` Task Scheduler job (`C55BPwmNative`) that runs for ~1 second on logon and sleep/hibernate wake, starts `C55BPwm` only if Test Signing is active, applies `native`, and exits immediately (**0 background processes, 0% CPU**):

```powershell
powershell -ExecutionPolicy Bypass -File ".\scripts\install_autostart.ps1"
```

Optional tuning:
```powershell
# Customize perceptual curve steepness (default Gamma=2.0, MinByte=1 -> 3/937 ticks)
powershell -ExecutionPolicy Bypass -File ".\scripts\install_autostart.ps1" -Gamma 2.2 -MinByte 1

# Optional Option B: combine native + lightweight remap daemon to reach 1/937 (0.11%) at 0%
powershell -ExecutionPolicy Bypass -File ".\scripts\install_autostart.ps1" -RemapMode -MinTicks 1 -Gamma 2.0
```

---

## Brightness Curve (Default `native`, `Gamma = 2.0`, `MinByte = 1`)

| Windows Level | Stock Toshiba BIOS (`0xC8254`) | Native Fix `BCLM` Byte | Native Fix Hardware PWM (`0xC8254`) |
|---:|---:|---:|---:|
| `0%` | `507 / 937` (`54.11%`) | `1 / 255` | **`3 / 937` (`0.32%`)** |
| `10%` | `549 / 937` (`58.59%`) | `4 / 255` | `14 / 937` (`1.49%`) |
| `20%` | `591 / 937` (`63.07%`) | `11 / 255` | `40 / 937` (`4.27%`) |
| `30%` | `634 / 937` (`67.66%`) | `24 / 255` | `88 / 937` (`9.39%`) |
| `50%` | `720 / 937` (`76.84%`) | `64 / 255` | `235 / 937` (`25.08%`) |
| `70%` | `806 / 937` (`86.02%`) | `125 / 255` | `459 / 937` (`48.99%`) |
| `100%` | `937 / 937` (`100.00%`) | `255 / 255` | `937 / 937` (`100.00%`) |

> **Note on Intel DPST:** If *Display Power Saving Technology* (DPST) is enabled on battery (default `Level=6`), Intel dynamically lowers PWM on dark windows (so `100%` on a dark terminal may read `~671 / 937`). Disable DPST in **Intel HD Graphics Control Panel -> Power -> On Battery** if you prefer fixed brightness independent of screen content.

---

## CLI Reference

Run `cli\c55b-pwm.exe` from an elevated terminal:

```text
c55b-pwm.exe status                             Read live BAR0, CTL1/CTL2, Period, Duty, and Windows brightness
c55b-pwm.exe opreg                              Read Intel OpRegion MB3 (ASLS, ARDY, TCHE, PFMB, live BCLM)
c55b-pwm.exe native [gamma=2.0] [min_byte=1]    Apply native zero-flicker curve via Intel OpRegion BCLM + ASLE PFMB
c55b-pwm.exe native-restore                     Restore original BIOS OpRegion BCLM/PFMB
c55b-pwm.exe preview <ticks|%> [secs=5]         Safe test with kernel deadman auto-revert timer
c55b-pwm.exe remap [min_ticks=1] [gamma=2.0]    Optional full-range daemon (unlocks 1/937 = 0.11%)
c55b-pwm.exe restore                            Restore initial PWM duty
```

---

## Complete Rollback / Uninstall

To revert everything cleanly (removes Scheduled Tasks, restores BIOS `BCLM`/brightness, stops & deletes `C55BPwm`, deletes `C:\ProgramData\C55BPwm`, removes the local test certificate, and disables Test Signing Mode):

```powershell
powershell -ExecutionPolicy Bypass -File ".\scripts\rollback_all.ps1"
```

Then reboot Windows.

---

## Building from Source

- **CLI only** (uses built-in Windows .NET Framework 4.x `csc.exe`, zero downloads):
  ```powershell
  powershell -ExecutionPolicy Bypass -File ".\scripts\build.ps1" -CliOnly
  ```
- **Driver + CLI** (requires portable [`llvm-mingw` `ucrt-x86_64`](https://github.com/mstorsjo/llvm-mingw/releases)):
  ```powershell
  powershell -ExecutionPolicy Bypass -File ".\scripts\build.ps1" -ToolchainDir "C:\path\to\llvm-mingw-ucrt-x86_64"
  ```
  `build.ps1` compiles `driver\c55b_pwm.sys` with `-ffreestanding -mno-sse -mno-sse2 -mno-mmx -msoft-float`, sets `IMAGE_SCN_MEM_NOT_PAGED` on all runtime sections, and patches a valid PE CheckSum via `imagehlp.dll`.

---

## Related Project

- [toshiba-c55b-hotkey-fix](https://github.com/adammoi/toshiba-c55b-hotkey-fix) — User-mode ACPI hotkey bridge (`F4`/`F5`/`F12`) and OSD for Toshiba Satellite C55-B on Windows 10.

## License

[MIT](LICENSE)
