# Perbaikan Hardware PWM Backlight Toshiba Satellite C55-B

[![Bahasa: English](https://img.shields.io/badge/lang-English-blue.svg)](README.md)
[![Bahasa: Bahasa Indonesia](https://img.shields.io/badge/lang-Bahasa%20Indonesia-red.svg)](README.id.md)
[![Lisensi: MIT](https://img.shields.io/badge/License-MIT-green.svg)](LICENSE)

Peredupan **hardware LED PWM asli** di bawah `0%` Windows untuk **Toshiba Satellite C55-B** (Compal `ZSWAA` / `LA-B301P`, Intel Haswell-ULT HD Graphics 4400) — **tanpa flick/kedip, tanpa proses background, 0% CPU idle, dan tanpa memodifikasi `igdkmd64.sys`**.

> **Hasil:** Menurunkan PWM backlight minimum pada `0%` Windows dari **`507 / 937` (`54,11%`)** menjadi **`3 / 937` (`0,32%`)** secara native langsung di dalam driver Intel resmi (`igdkmd64.sys`), dengan kurva perseptual gamma `2.0` dari `0%..100%`.

---

## Akar Masalah (Ringkasan Reverse Engineering)

Pada Toshiba Satellite C55-B (`BIOS 1.30`, `igdkmd64.sys` `20.19.15.5171`), tingkat kecerahan `0%` di Windows tetap menyilaukan di ruangan gelap karena:

1. **Tabel `BCLM` BIOS di Intel OpRegion:** BIOS Toshiba mengisi Intel IGD OpRegion Mailbox 3 `BCLM` (`ASLS + 0x31C`) dengan `[0% -> 138/255] [1% -> 139/255]`, sehingga `0%` Windows dipetakan ke **`138 / 255 = 54,11%`** (`507 / 937` tick pada register PCH PWM `200 Hz` di `0xC8254`).
2. **Batas minimum internal driver (`[blc + 0x34]`):** `igdkmd64.sys` menerapkan batas bawah VBT setelah interpolasi `BCLM`. Tidak ada API user-mode (`WmiMonitorBrightnessMethods`, `D3DKMTEscape`, `igfxDH.dll`, maupun eDP DPCD) yang dapat menurunkannya.
3. **Method ACPI `AINT` tidak membuka `PFMB`:** `SaSsdt` Toshiba tidak mengekspos ASLE Callback #8 (`PFMB`), padahal `igdkmd64.sys` sudah mendukungnya (`TCHE` bit 3 = `1`).

### Cara Kerja Solusi Ini

Alih-alih melawan `igdkmd64.sys` memakai polling terus-menerus atau mem-patch driver kernel bertanda tangan, **`c55b_pwm.sys`** memakai **protokol resmi Intel IGD OpRegion Mailbox 3**:

1. Menemukan `PCI 00:02.0` (`VID 0x8086`, `DID 0x0A16`) secara dinamis, memetakan `ASLS` (dengan verifikasi ketat signature `"IntelGraphicsMem"`), lalu menulis kurva perseptual gamma `2.0` ke **`BCLM`** (`0% -> 1/255` sampai `100% -> 255/255`).
2. Menulis `PFMB = 0x00000101` (Min Brightness Valid = `1`, Min = `1/255`) + `ASLC = 0x08`, lalu memicu interrupt resmi Intel **`ASLE`** (`PCI 00:02.0` offset `0xE4 = 1`).
3. `igdkmd64.sys` mengeksekusi callback ASLE resminya, menurunkan batas minimum internal ke `1/255`, dan secara native mengendalikan **`0xC8254`** dari **`3 / 937` (`0,32%`)** hingga **`937 / 937` (`100%`)** — **0 flick, 0 daemon background, 0% CPU**.

---

## Persyaratan & Kompatibilitas

| Persyaratan | Keterangan |
|---|---|
| **GPU (Kunci Hardware Ketat)** | **Intel Haswell-ULT HD Graphics 4400** (`PCI\VEN_8086&DEV_0A16`, mis. Core i3-4005U / i3-4010U / i5-4200U / i5-4210U / i7-4500U / i7-4510U).<br>**Tidak didukung:** Varian C55-B Celeron/Pentium Bay Trail N2830/N3540 (`DEV_0F31`). |
| **OS** | Windows 10 / Windows 11 **64-bit (x64)** |
| **Versi Layar & BIOS** | Berjalan di **berbagai panel LCD** dan **berbagai versi BIOS** selama menggunakan GPU `DEV_0A16` dengan Intel IGD OpRegion (`"IntelGraphicsMem"`, `TCHE` bit 3 `PFMB_EN=1`) dan PCH PWM (`0xC8250` / `0xC8254`). Semua alamat (`BAR0`, `ASLS`, `Period`, `BCLM`) dideteksi otomatis saat runtime (tidak ada alamat hardcoded). |
| **Secure Boot** | Wajib **OFF** di BIOS/UEFI (syarat Windows untuk Test Signing Mode). |
| **Dependensi Tambahan** | **Tidak perlu install apa pun** jika memakai rilis prebuilt (cukup PowerShell & .NET Framework 4.x bawaan Windows). Jika ingin kompilasi sendiri dari source, butuh [`llvm-mingw`](https://github.com/mstorsjo/llvm-mingw/releases) (`ucrt-x86_64`). |

---

## Keamanan & Proteksi (Anti-BYOVD & Anti-Blank-Screen)

Driver ini sengaja dibuat sangat sempit dan aman agar tidak bisa merusak Windows atau membuat layar mati total:

- **Bukan BYOVD:** Tidak menyediakan IOCTL baca/tulis memori fisik, MMIO, atau PCI sembarangan. Terkunci keras ke `PCI 00:02.0` (`VID 0x8086`, `DID 0x0A16`, `BaseClass 0x03`, `BAR0` kelipatan 4 MB), hanya memetakan 1 halaman PWM (`BAR0 + 0xC8000`) dan OpRegion `"IntelGraphicsMem"`.
- **Anti layar mati gelap total:** Menolak nilai `0` tick (`MinByte >= 1`, `Duty >= 1`), menjaga 16-bit period PWM tetap utuh, otomatis skip jika layar sedang mati/sleep (`CTL1`/`CTL2 == 0xFFFFFFFF` atau `PWM Enable == 0`), serta menyediakan kernel deadman timer (`KTIMER` + `KDPC`) untuk mode uji `preview`.
- **Khusus Administrator/SYSTEM:** Ditegakkan di `IRP_MJ_CREATE` lewat `SeTokenIsAdmin()`.
- **Manual-start (`start= demand`):** Disalin ke `C:\ProgramData\C55BPwm\` (tidak menyentuh `C:\Windows\System32\drivers`). Boot Windows & Safe Mode tetap 100% aman.
- **Rollback total 1 perintah:** `DriverUnload` dan `scripts\rollback_all.ps1` memulihkan `BCLM` asli BIOS, menghapus Task Scheduler, menghapus service & sertifikat test lokal, lalu mematikan Test Signing Mode.

---

## Cara Pasang (Quick Start)

Unduh paket rilis terbaru dari halaman **[Releases](../../releases)** lalu ekstrak (atau kompilasi sendiri dari source di bawah). Buka **PowerShell (Run as Administrator)** di dalam folder hasil ekstrak:

### 1. Aktifkan Test Signing & Tanda Tangani Driver Secara Lokal
Script ini otomatis membuat System Restore Point, backup BCD (`bcd_backup.bak`), membuat sertifikat lokal (`CN=C55B-PWM Local Test Driver`), menandatangani `driver\c55b_pwm.sys`, dan mengaktifkan Test Signing Mode:

```powershell
powershell -ExecutionPolicy Bypass -File ".\scripts\setup_testsigning.ps1"
```

**Reboot Windows** agar Test Signing Mode aktif.

### 2. Muat Driver & Uji Mode Native (Zero-Flicker)
Setelah reboot, buka **PowerShell (Run as Administrator)**:

```powershell
# Muat driver manual-start (C55BPwm) & baca status PWM + OpRegion
powershell -ExecutionPolicy Bypass -File ".\scripts\load_driver.ps1"

# Terapkan kurva native Intel OpRegion gamma 2.0 (0% -> 3/937 [0,32%], 100% -> 937/937)
.\cli\c55b-pwm.exe native
```

Coba tekan tombol brightness (`0% <-> 10% <-> 100%`). Transisi langsung mulus tanpa flick dan tanpa proses background apa pun.

### 3. Pasang Auto-Start One-Shot (Opsional, Direkomendasikan)
Memasang Task Scheduler `SYSTEM` (`C55BPwmNative`) yang berjalan ~1 detik saat login dan bangun dari sleep/hibernate, memuat `C55BPwm` hanya jika Test Signing aktif, menerapkan `native`, lalu langsung keluar (**0 proses background, 0% CPU**):

```powershell
powershell -ExecutionPolicy Bypass -File ".\scripts\install_autostart.ps1"
```

Kustomisasi opsional:
```powershell
# Ubah kelengkungan kurva (bawaan Gamma=2.0, MinByte=1 -> 3/937 tick)
powershell -ExecutionPolicy Bypass -File ".\scripts\install_autostart.ps1" -Gamma 2.2 -MinByte 1

# Opsi B (opsional): gabungkan native + daemon remap ringan agar 0% turun ekstra ke 1/937 (0,11%)
powershell -ExecutionPolicy Bypass -File ".\scripts\install_autostart.ps1" -RemapMode -MinTicks 1 -Gamma 2.0
```

---

## Kurva Kecerahan (Bawaan `native`, `Gamma = 2.0`, `MinByte = 1`)

| Level Windows | Bawaan BIOS Toshiba (`0xC8254`) | Byte `BCLM` Native | Hardware PWM Native (`0xC8254`) |
|---:|---:|---:|---:|
| `0%` | `507 / 937` (`54,11%`) | `1 / 255` | **`3 / 937` (`0,32%`)** |
| `10%` | `549 / 937` (`58,59%`) | `4 / 255` | `14 / 937` (`1,49%`) |
| `20%` | `591 / 937` (`63,07%`) | `11 / 255` | `40 / 937` (`4,27%`) |
| `30%` | `634 / 937` (`67,66%`) | `24 / 255` | `88 / 937` (`9,39%`) |
| `50%` | `720 / 937` (`76,84%`) | `64 / 255` | `235 / 937` (`25,08%`) |
| `70%` | `806 / 937` (`86,02%`) | `125 / 255` | `459 / 937` (`48,99%`) |
| `100%` | `937 / 937` (`100,00%`) | `255 / 255` | `937 / 937` (`100,00%`) |

> **Catatan tentang Intel DPST:** Jika *Display Power Saving Technology* (DPST) aktif saat baterai (bawaan `Level=6`), driver Intel otomatis meredupkan jendela gelap (sehingga `100%` di jendela terminal gelap bisa terbaca `~671 / 937`). Matikan DPST di **Intel HD Graphics Control Panel -> Power -> On Battery** bila ingin kecerahan tetap konsisten tanpa dipengaruhi isi layar.

---

## Referensi CLI

Jalankan `cli\c55b-pwm.exe` di terminal Administrator:

```text
c55b-pwm.exe status                             Baca BAR0, CTL1/CTL2, Period, Duty, dan brightness Windows
c55b-pwm.exe opreg                              Baca Intel OpRegion MB3 (ASLS, ARDY, TCHE, PFMB, BCLM live)
c55b-pwm.exe native [gamma=2.0] [min_byte=1]    Terapkan kurva native zero-flicker lewat Intel OpRegion BCLM + ASLE PFMB
c55b-pwm.exe native-restore                     Kembalikan OpRegion BCLM/PFMB asli BIOS
c55b-pwm.exe preview <ticks|%> [detik=5]        Tes aman dengan kernel deadman timer auto-revert
c55b-pwm.exe remap [min_ticks=1] [gamma=2.0]    Daemon opsional rentang penuh (buka sampai 1/937 = 0,11%)
c55b-pwm.exe restore                            Pulihkan duty PWM awal
```

---

## Batal Total / Uninstall (Rollback)

Untuk membersihkan total (hapus Task Scheduler, pulihkan `BCLM` BIOS & brightness, stop & hapus service `C55BPwm`, hapus `C:\ProgramData\C55BPwm`, hapus sertifikat test lokal, dan matikan Test Signing Mode):

```powershell
powershell -ExecutionPolicy Bypass -File ".\scripts\rollback_all.ps1"
```

Lalu reboot Windows.

---

## Kompilasi dari Source

- **CLI saja** (memakai `csc.exe` bawaan .NET Framework 4.x Windows, tanpa unduhan tambahan):
  ```powershell
  powershell -ExecutionPolicy Bypass -File ".\scripts\build.ps1" -CliOnly
  ```
- **Driver + CLI** (membutuhkan [`llvm-mingw` `ucrt-x86_64`](https://github.com/mstorsjo/llvm-mingw/releases) portabel):
  ```powershell
  powershell -ExecutionPolicy Bypass -File ".\scripts\build.ps1" -ToolchainDir "C:\path\to\llvm-mingw-ucrt-x86_64"
  ```

---

## Proyek Terkait

- [toshiba-c55b-hotkey-fix](https://github.com/adammoi/toshiba-c55b-hotkey-fix) — Bridge hotkey ACPI (`F4`/`F5`/`F12`) user-mode dan OSD untuk Toshiba Satellite C55-B di Windows 10.

## Lisensi

[MIT](LICENSE)
