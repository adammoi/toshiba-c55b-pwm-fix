#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Memuat c55b_pwm.sys secara MANUAL (start= demand, TIDAK auto-start saat boot) lalu tes baca status read-only.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $PSScriptRoot
$SysSrc = Join-Path $Root 'driver\c55b_pwm.sys'
$CliPath = Join-Path $Root 'cli\c55b-pwm.exe'
$InstallDir = 'C:\ProgramData\C55BPwm'
$SysDst = Join-Path $InstallDir 'c55b_pwm.sys'
$SvcName = 'C55BPwm'

# 1. Wajib Test Signing aktif
$opts = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions
if ($opts -notmatch 'TESTSIGNING') {
    throw "Test Signing belum aktif (SystemStartOptions='$opts'). Jalankan scripts\setup_testsigning.ps1 lalu REBOOT dulu."
}
Write-Host "[OK] Test Signing aktif." -ForegroundColor Green

# 2. Verifikasi file & tanda tangan (otomatis re-sign jika baru di-rebuild)
if (-not (Test-Path $SysSrc)) { throw "Tidak ditemukan: $SysSrc" }
$sig = Get-AuthenticodeSignature $SysSrc
if ($sig.Status -ne 'Valid') {
    $cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq 'CN=C55B-PWM Local Test Driver' } | Select-Object -First 1
    if (-not $cert) {
        throw "Signature c55b_pwm.sys tidak valid ($($sig.Status)) dan cert lokal tidak ada. Jalankan scripts\setup_testsigning.ps1 dulu."
    }
    Write-Host "Menandatangani ulang c55b_pwm.sys dengan sertifikat lokal..." -ForegroundColor Cyan
    $sig = Set-AuthenticodeSignature -FilePath $SysSrc -Certificate $cert -HashAlgorithm SHA256
    if ($sig.Status -ne 'Valid') {
        throw "Re-sign gagal ($($sig.Status)): $($sig.StatusMessage)"
    }
}
Write-Host "[OK] Signature c55b_pwm.sys valid." -ForegroundColor Green

# 3. Hentikan daemon/task/instance lama jika ada, lalu salin ke C:\ProgramData\C55BPwm (tidak menyentuh System32\drivers)
foreach ($tn in @('C55BPwmNative', 'C55BPwmRemap')) {
    $t = Get-ScheduledTask -TaskName $tn -ErrorAction SilentlyContinue
    if ($t) { Stop-ScheduledTask -TaskName $tn -ErrorAction SilentlyContinue }
}
Get-Process -Name 'c55b-pwm' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 250

& sc.exe stop $SvcName 2>$null | Out-Null
Start-Sleep -Milliseconds 300
& sc.exe delete $SvcName 2>$null | Out-Null
Start-Sleep -Milliseconds 300

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
Copy-Item -Path $SysSrc -Destination $SysDst -Force
if (Test-Path (Join-Path $InstallDir 'c55b-pwm.exe')) {
    Copy-Item -Path $CliPath -Destination (Join-Path $InstallDir 'c55b-pwm.exe') -Force
}

# 4. Buat service MANUAL-START (start= demand) -> jika crash/salah, Windows tetap boot normal 100%!
Write-Host "Mendaftarkan service kernel manual-start ($SvcName)..." -ForegroundColor Cyan
& sc.exe create $SvcName type= kernel start= demand error= normal binPath= "`"$SysDst`"" DisplayName= "Toshiba C55-B Safe PWM Driver"
if ($LASTEXITCODE -ne 0) { throw "sc create gagal (exit=$LASTEXITCODE)" }

Write-Host "Memulai driver $SvcName..." -ForegroundColor Cyan
& sc.exe start $SvcName
$startErr = $LASTEXITCODE
if ($startErr -ne 0) {
    & sc.exe delete $SvcName | Out-Null
    throw "sc start gagal (exit=$startErr). Service sudah dihapus otomatis."
}
Write-Host "[OK] Driver $SvcName berhasil berjalan!" -ForegroundColor Green

# 5. Tes baca read-only
if (Test-Path $CliPath) {
    Write-Host ""
    Write-Host "=== STATUS HARDWARE PWM & OPREGION (READ-ONLY) ===" -ForegroundColor Cyan
    & $CliPath status
    & $CliPath opreg
    Write-Host ""
    Write-Host "Langkah berikutnya:" -ForegroundColor Yellow
    Write-Host "  1. Terapkan kurva native zero-flicker: `"$CliPath`" native"
    Write-Host "  2. Pasang auto-start one-shot (0 proses background): powershell -ExecutionPolicy Bypass -File `"$Root\scripts\install_autostart.ps1`""
}
