#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Siapkan Test Signing + backup keamanan + tanda tangan sertifikat lokal untuk c55b_pwm.sys.
  TIDAK memuat driver secara otomatis (manual-start only).
#>
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $PSScriptRoot
$SysPath = Join-Path $Root 'driver\c55b_pwm.sys'
$BcdBackup = Join-Path $Root 'bcd_backup.bak'
$CertSubject = 'CN=C55B-PWM Local Test Driver'

if (-not (Test-Path $SysPath)) {
    throw "File driver tidak ditemukan: $SysPath"
}

# 1. Pastikan Secure Boot OFF (jika ON, bcdedit /set testsigning on akan ditolak)
$sb = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\SecureBoot\State' -ErrorAction SilentlyContinue).UEFISecureBootEnabled
if ($sb -eq 1) {
    throw "Secure Boot masih AKTIF di BIOS. Matikan Secure Boot dulu di BIOS lalu jalankan ulang script ini."
}
Write-Host "[OK] Secure Boot OFF." -ForegroundColor Green

# 2. Buat Windows System Restore Point (best-effort)
Write-Host "[1/4] Membuat System Restore Point..." -ForegroundColor Cyan
try {
    Checkpoint-Computer -Description "Before C55B-PWM Test Signing" -RestorePointType MODIFY_SETTINGS -ErrorAction Stop
    Write-Host "[OK] System Restore Point dibuat." -ForegroundColor Green
} catch {
    Write-Warning "System Restore Point dilewati: $($_.Exception.Message)"
}

# 3. Backup BCD sebelum ubah apa pun (hanya jika belum ada backup bersih)
Write-Host "[2/4] Backup konfigurasi boot (BCD)..." -ForegroundColor Cyan
if (-not (Test-Path $BcdBackup)) {
    & bcdedit.exe /export $BcdBackup
    if ($LASTEXITCODE -ne 0) { throw "bcdedit /export gagal (exit=$LASTEXITCODE)" }
    Write-Host "[OK] BCD di-backup ke $BcdBackup" -ForegroundColor Green
} else {
    Write-Host "[OK] Backup BCD bersih sudah ada: $BcdBackup" -ForegroundColor Green
}

# 4. Buat & pasang sertifikat test signing lokal, lalu sign c55b_pwm.sys
Write-Host "[3/4] Membuat/memverifikasi sertifikat lokal & menandatangani c55b_pwm.sys..." -ForegroundColor Cyan
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $CertSubject } | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $CertSubject `
        -KeyAlgorithm RSA `
        -KeyLength 2048 `
        -HashAlgorithm SHA256 `
        -CertStoreLocation Cert:\LocalMachine\My `
        -NotAfter (Get-Date).AddYears(5)
}

$tmpCer = Join-Path $env:TEMP 'c55b_pwm_test.cer'
Export-Certificate -Cert $cert -FilePath $tmpCer -Force | Out-Null
try {
    if (-not (Get-ChildItem Cert:\LocalMachine\Root | Where-Object { $_.Thumbprint -eq $cert.Thumbprint })) {
        Import-Certificate -FilePath $tmpCer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
    }
    if (-not (Get-ChildItem Cert:\LocalMachine\TrustedPublisher | Where-Object { $_.Thumbprint -eq $cert.Thumbprint })) {
        Import-Certificate -FilePath $tmpCer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
    }
} finally {
    Remove-Item $tmpCer -Force -ErrorAction SilentlyContinue
}

$sig = Set-AuthenticodeSignature -FilePath $SysPath -Certificate $cert -HashAlgorithm SHA256
if ($sig.Status -ne 'Valid') {
    throw "Signing gagal: Status=$($sig.Status) Message=$($sig.StatusMessage)"
}
Write-Host "[OK] c55b_pwm.sys valid-signed (Thumbprint=$($cert.Thumbprint))." -ForegroundColor Green

# 5. Aktifkan Test Signing Mode
Write-Host "[4/4] Mengaktifkan Test Signing Mode..." -ForegroundColor Cyan
& bcdedit.exe /set testsigning on
if ($LASTEXITCODE -ne 0) { throw "bcdedit /set testsigning on gagal (exit=$LASTEXITCODE)" }

Write-Host ""
Write-Host "=== SELESAI ===" -ForegroundColor Yellow
Write-Host "1. REBOOT Windows sekarang agar Test Signing Mode aktif."
Write-Host "2. Setelah reboot, jalankan scripts\load_driver.ps1 (Run as Administrator)."
Write-Host "3. Untuk batal total kapan saja: jalankan scripts\rollback_all.ps1 (Run as Administrator)."
