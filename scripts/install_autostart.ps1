#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Pasang Task Scheduler aman untuk Toshiba C55-B PWM fix (driver tetap manual-start / start= demand).
  Default (Opsi A — native murni): one-shot saat login & bangun sleep, 0 proses background, 0% CPU, 0 glitch.
  Gunakan -RemapMode untuk Opsi B (native + daemon remap sampai 1/937 tick).
#>
param(
    [double]$Gamma = 2.0,
    [int]$MinByte = 1,
    [switch]$RemapMode,
    [int]$MinTicks = 1
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ($Gamma -lt 1.0 -or $Gamma -gt 4.0) { throw "Gamma harus 1.0..4.0." }
if ($MinByte -lt 1 -or $MinByte -gt 255) { throw "MinByte harus 1..255." }
if ($MinTicks -lt 1 -or $MinTicks -gt 500) { throw "MinTicks harus 1..500." }

$Root = Split-Path -Parent $PSScriptRoot
$InstallDir = 'C:\ProgramData\C55BPwm'
$SysSrc = Join-Path $Root 'driver\c55b_pwm.sys'
$CliSrc = Join-Path $Root 'cli\c55b-pwm.exe'
$CliDst = Join-Path $InstallDir 'c55b-pwm.exe'
$TaskName = if ($RemapMode) { 'C55BPwmRemap' } else { 'C55BPwmNative' }
$RunnerPath = if ($RemapMode) { Join-Path $InstallDir 'start_remap.ps1' } else { Join-Path $InstallDir 'apply_native.ps1' }

if (-not (Test-Path $CliSrc)) { throw "Tidak ditemukan: $CliSrc" }
if (-not (Test-Path $SysSrc)) { throw "Tidak ditemukan: $SysSrc" }

# Pastikan driver sudah terpasang (service C55BPwm ada, start= demand)
$svc = Get-Service -Name 'C55BPwm' -ErrorAction SilentlyContinue
if (-not $svc) {
    throw "Service C55BPwm belum terpasang. Jalankan scripts\load_driver.ps1 dulu."
}

# Bersihkan task & daemon lama dulu agar c55b-pwm.exe tidak terkunci saat disalin
foreach ($tn in @('C55BPwmNative', 'C55BPwmRemap')) {
    Stop-ScheduledTask -TaskName $tn -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $tn -Confirm:$false -ErrorAction SilentlyContinue
}
Get-Process -Name 'c55b-pwm' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
Copy-Item -Path $CliSrc -Destination $CliDst -Force

$gammaStr = $Gamma.ToString('0.00', [System.Globalization.CultureInfo]::InvariantCulture)

if ($RemapMode) {
    $runnerContent = @"
`$ErrorActionPreference = 'SilentlyContinue'
# Hanya jalan jika Test Signing aktif (aman terhadap Safe Mode / rollback)
`$opts = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions
if (`$opts -notmatch 'TESTSIGNING') { exit 0 }
& sc.exe start C55BPwm | Out-Null
Start-Sleep -Milliseconds 300
& '$CliDst' native $gammaStr $MinByte | Out-Null
& '$CliDst' remap $MinTicks $gammaStr --quiet --no-restore
"@
    Set-Content -Path $RunnerPath -Value $runnerContent -Encoding UTF8

    $action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$RunnerPath`""
    $trigger = New-ScheduledTaskTrigger -AtLogOn
    $principal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Days 0) -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 1)

    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Description "Toshiba C55-B PWM native + remap daemon (0-100% -> $MinTicks..937 ticks, gamma $gammaStr)" | Out-Null
    Start-ScheduledTask -TaskName $TaskName

    Write-Host "[OK] Auto-start Opsi B '$TaskName' terpasang & dijalankan (native + remap min=$MinTicks tick, gamma=$gammaStr)." -ForegroundColor Green
} else {
    $runnerContent = @"
`$ErrorActionPreference = 'SilentlyContinue'
# Hanya jalan jika Test Signing aktif (aman terhadap Safe Mode / rollback)
`$opts = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control').SystemStartOptions
if (`$opts -notmatch 'TESTSIGNING') { exit 0 }
& sc.exe start C55BPwm | Out-Null
Start-Sleep -Milliseconds 300
& '$CliDst' native $gammaStr $MinByte | Out-Null
"@
    Set-Content -Path $RunnerPath -Value $runnerContent -Encoding UTF8

    $action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$RunnerPath`""
    $logonTrigger = New-ScheduledTaskTrigger -AtLogOn

    # Re-apply otomatis saat bangun dari Sleep / Hibernate (event-driven, 0 background process)
    $cimClass = Get-CimClass -ClassName MSFT_TaskEventTrigger -Namespace Root/Microsoft/Windows/TaskScheduler
    $wakeTrigger = New-CimInstance -CimClass $cimClass -ClientOnly
    $wakeTrigger.Enabled = $true
    $wakeTrigger.Subscription = '<QueryList><Query Id="0" Path="System"><Select Path="System">*[System[Provider[@Name=''Microsoft-Windows-Power-Troubleshooter''] and EventID=1]]</Select></Query></QueryList>'

    $principal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 2) -StartWhenAvailable

    Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger @($logonTrigger, $wakeTrigger) -Principal $principal -Settings $settings -Description "Toshiba C55-B one-shot native Intel OpRegion PWM curve (gamma $gammaStr, min $MinByte/255, zero daemon)" | Out-Null
    Start-ScheduledTask -TaskName $TaskName

    Write-Host "[OK] Auto-start Opsi A '$TaskName' terpasang & dijalankan (native murni: gamma=$gammaStr, min=$MinByte/255)." -ForegroundColor Green
    Write-Host "One-shot saat login & bangun sleep -> langsung keluar (0 proses background, 0% CPU)."
}

Write-Host "Driver C55BPwm tetap manual-start (start= demand), jadi Safe Mode & boot Windows 100% aman."
Write-Host "Untuk batal total kapan saja: jalankan scripts\rollback_all.ps1 (Run as Administrator)."
