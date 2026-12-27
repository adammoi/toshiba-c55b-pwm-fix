#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Bersihkan total: hapus Task Scheduler, stop daemon, restore brightness, stop & hapus service C55BPwm,
  hapus C:\ProgramData\C55BPwm, hapus test cert, matikan Test Signing.
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Continue'

$Root = Split-Path -Parent $PSScriptRoot
$CliPath = Join-Path $Root 'cli\c55b-pwm.exe'
$InstallDir = 'C:\ProgramData\C55BPwm'
$SvcName = 'C55BPwm'
$TaskNames = @('C55BPwmNative', 'C55BPwmRemap')
$CertSubject = 'CN=C55B-PWM Local Test Driver'

# 1. Hapus Task Scheduler & hentikan daemon c55b-pwm jika berjalan
Write-Host "[1/6] Menghapus Task Scheduler & menghentikan c55b-pwm..." -ForegroundColor Cyan
foreach ($tn in $TaskNames) {
    Stop-ScheduledTask -TaskName $tn -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $tn -Confirm:$false -ErrorAction SilentlyContinue
}
Get-Process -Name 'c55b-pwm' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

# 2. Coba pulihkan OpRegion BCLM/PFMB & brightness awal dulu jika driver sedang jalan
if (Test-Path $CliPath) {
    Write-Host "[2/6] Memulihkan Intel OpRegion & brightness awal (jika driver aktif)..." -ForegroundColor Cyan
    & $CliPath native-restore 2>$null | Out-Null
    & $CliPath restore 2>$null | Out-Null
}

# 3. Stop & delete service
Write-Host "[3/6] Menghentikan & menghapus service $SvcName..." -ForegroundColor Cyan
& sc.exe stop $SvcName 2>$null | Out-Null
Start-Sleep -Milliseconds 400
& sc.exe delete $SvcName 2>$null | Out-Null

# 4. Hapus salinan driver & CLI
Write-Host "[4/6] Menghapus $InstallDir..." -ForegroundColor Cyan
if (Test-Path $InstallDir) {
    Remove-Item -Path $InstallDir -Recurse -Force -ErrorAction SilentlyContinue
}

# 5. Hapus sertifikat test lokal dari semua store
Write-Host "[5/6] Menghapus sertifikat test lokal..." -ForegroundColor Cyan
foreach ($store in @('Cert:\LocalMachine\My', 'Cert:\LocalMachine\Root', 'Cert:\LocalMachine\TrustedPublisher')) {
    Get-ChildItem $store | Where-Object { $_.Subject -eq $CertSubject } | Remove-Item -Force -ErrorAction SilentlyContinue
}

# 6. Matikan Test Signing Mode
Write-Host "[6/6] Mematikan Test Signing Mode..." -ForegroundColor Cyan
& bcdedit.exe /set testsigning off

Write-Host ""
Write-Host "=== ROLLBACK SELESAI ===" -ForegroundColor Green
Write-Host "Reboot Windows agar Test Signing Mode mati sepenuhnya."
