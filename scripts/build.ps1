<#
.SYNOPSIS
  Build c55b-pwm.exe (via built-in Windows .NET csc.exe) and optionally c55b_pwm.sys (via llvm-mingw clang).
  Marks driver runtime sections IMAGE_SCN_MEM_NOT_PAGED and patches valid PE CheckSum via imagehlp.dll.
#>
param(
    [string]$ToolchainDir = '',
    [switch]$CliOnly
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$Root = Split-Path -Parent $PSScriptRoot
$CliSrc = Join-Path $Root 'cli\c55b_pwm_cli.cs'
$CliOut = Join-Path $Root 'cli\c55b-pwm.exe'
$DrvSrc = Join-Path $Root 'driver\c55b_pwm.c'
$DrvOut = Join-Path $Root 'driver\c55b_pwm.sys'

# 1. Build CLI using built-in Windows .NET Framework 4.x csc.exe
$csc = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { throw "csc.exe not found at $csc" }
Write-Host "[1/2] Building cli\c55b-pwm.exe..." -ForegroundColor Cyan
& $csc /nologo /warn:4 /warnaserror+ /optimize+ /r:System.Management.dll /out:$CliOut $CliSrc
if ($LASTEXITCODE -ne 0) { throw "csc.exe failed (exit=$LASTEXITCODE)" }
Write-Host "[OK] Built $CliOut" -ForegroundColor Green

if ($CliOnly) { return }

# 2. Build WDM x64 kernel driver using llvm-mingw (ucrt x86_64)
if (-not $ToolchainDir) {
    $clangCmd = Get-Command 'clang.exe' -ErrorAction SilentlyContinue
    if ($clangCmd) {
        $ToolchainDir = Split-Path -Parent (Split-Path -Parent $clangCmd.Source)
    }
}
if (-not $ToolchainDir -or -not (Test-Path (Join-Path $ToolchainDir 'bin\clang.exe'))) {
    throw "llvm-mingw toolchain not found. Pass -ToolchainDir <path-to-llvm-mingw-ucrt-x86_64> or use -CliOnly."
}

$clang = Join-Path $ToolchainDir 'bin\clang.exe'
Write-Host "[2/2] Building driver\c55b_pwm.sys with $clang..." -ForegroundColor Cyan
& $clang `
    -target x86_64-w64-mingw32 -O2 -Wall -Wextra -Werror `
    -ffreestanding -fno-stack-protector -mno-sse -mno-sse2 -mno-mmx -msoft-float `
    -D_AMD64_ -DAMD64 -D_WIN64 -DNTDDI_VERSION=0x0A000000 -D_WIN32_WINNT=0x0A00 `
    -isystem (Join-Path $ToolchainDir 'include\ddk') `
    -isystem (Join-Path $ToolchainDir 'include') `
    -I (Join-Path $Root 'driver') `
    -nostdlib -fuse-ld=lld `
    -Xlinker /subsystem:native -Xlinker /driver -Xlinker /entry:DriverEntry `
    -Xlinker /release -Xlinker /tsaware:no -Xlinker /dynamicbase -Xlinker /nxcompat -Xlinker /highentropyva `
    $DrvSrc `
    -L (Join-Path $ToolchainDir 'x86_64-w64-mingw32\lib') -lntoskrnl -lhal `
    -o $DrvOut
if ($LASTEXITCODE -ne 0) { throw "clang failed (exit=$LASTEXITCODE)" }

# Finalize PE: set IMAGE_SCN_MEM_NOT_PAGED (0x08000000) on runtime sections and compute valid PE CheckSum
Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class PeFinalizer {
    [DllImport("imagehlp.dll", SetLastError = true)]
    static extern IntPtr CheckSumMappedFile(byte[] baseAddress, uint fileLength, out uint headerSum, out uint checkSum);

    public static uint FinalizeDriver(string path) {
        byte[] raw = File.ReadAllBytes(path);
        int peOff = BitConverter.ToInt32(raw, 0x3C);
        ushort numSec = BitConverter.ToUInt16(raw, peOff + 6);
        ushort optSize = BitConverter.ToUInt16(raw, peOff + 20);
        int secTable = peOff + 24 + optSize;

        string[] nonPagedNames = { ".text", ".rdata", ".data", ".pdata", ".idata", ".buildid" };
        for (int i = 0; i < numSec; i++) {
            int off = secTable + i * 40;
            string name = Encoding.ASCII.GetString(raw, off, 8).TrimEnd('\0');
            foreach (string np in nonPagedNames) {
                if (name == np) {
                    uint chars = BitConverter.ToUInt32(raw, off + 36);
                    chars |= 0x08000000U; // IMAGE_SCN_MEM_NOT_PAGED
                    byte[] cb = BitConverter.GetBytes(chars);
                    Buffer.BlockCopy(cb, 0, raw, off + 36, 4);
                    break;
                }
            }
        }

        uint hdrSum, chkSum;
        CheckSumMappedFile(raw, (uint)raw.Length, out hdrSum, out chkSum);
        byte[] sumBytes = BitConverter.GetBytes(chkSum);
        Buffer.BlockCopy(sumBytes, 0, raw, peOff + 24 + 64, 4);

        File.WriteAllBytes(path, raw);
        return chkSum;
    }
}
"@

$chk = [PeFinalizer]::FinalizeDriver($DrvOut)
Write-Host ("[OK] Finalized {0}: NonPaged set, CheckSum=0x{1:X}" -f $DrvOut, $chk) -ForegroundColor Green
