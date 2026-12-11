# Provisions a fresh Windows 11 VM for building luvr and running native
# tests over ssh. Run once in an elevated PowerShell:
#
#   powershell -ExecutionPolicy Bypass -File setup.ps1 -PublicKey "ssh-ed25519 AAAA... you@laptop"
#
# Safe to run again.

param([Parameter(Mandatory = $true)][string]$PublicKey)

$ErrorActionPreference = 'Stop'

$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this from an elevated PowerShell.'
}

Add-WindowsCapability -Online -Name OpenSSH.Server~~~~0.0.1.0 | Out-Null
Set-Service sshd -StartupType Automatic
Start-Service sshd

# The rule that comes with the capability doesn't always cover the Public
# profile, which is what the VM's network is.
if (-not (Get-NetFirewallRule -Name sshd-luvr -ErrorAction SilentlyContinue)) {
    New-NetFirewallRule -Name sshd-luvr -DisplayName 'OpenSSH Server (luvr)' -Enabled True `
        -Direction Inbound -Protocol TCP -Action Allow -LocalPort 22 -Profile Any | Out-Null
}

# cmd rather than PowerShell, so that binary stdin (the tar stream from
# sync.sh) reaches the command unchanged, and so that m.bat in the current
# directory is found without a .\ prefix.
New-ItemProperty HKLM:\SOFTWARE\OpenSSH -Name DefaultShell -PropertyType String -Force `
    -Value C:\Windows\System32\cmd.exe | Out-Null

# sshd ignores ~\.ssh\authorized_keys for members of Administrators, and
# ignores this file too unless only Administrators and SYSTEM can access it.
$keys = 'C:\ProgramData\ssh\administrators_authorized_keys'
Set-Content -Path $keys -Value $PublicKey -Encoding ascii
icacls $keys /inheritance:r /grant 'Administrators:F' /grant 'SYSTEM:F' | Out-Null

$winget = @('--exact', '--silent', '--accept-source-agreements', '--accept-package-agreements')
# A newer Build Tools release may have its own id. vc.cmd finds any
# version through vswhere.
winget install @winget --id Microsoft.VisualStudio.2022.BuildTools --override `
    '--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
winget install @winget --id LLVM.LLVM
winget install @winget --id Python.Python.3.12 --scope machine
winget install @winget --id Git.Git
winget install @winget --id Microsoft.WinDbg

# A crashing test exits immediately rather than waiting on an error dialog
# that nobody can see over ssh. A minidump is written for each crash.
New-Item -ItemType Directory -Force C:\dumps | Out-Null
$wer = 'HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting'
Set-ItemProperty $wer -Name DontShowUI -Value 1
New-Item "$wer\LocalDumps" -Force | Out-Null
Set-ItemProperty "$wer\LocalDumps" -Name DumpFolder -Value C:\dumps
Set-ItemProperty "$wer\LocalDumps" -Name DumpCount -Value 20
Set-ItemProperty "$wer\LocalDumps" -Name DumpType -Value 1

# Defender scans every .obj and .exe as it's written, which makes builds
# and test runs noticeably slower.
New-Item -ItemType Directory -Force C:\luvr | Out-Null
Add-MpPreference -ExclusionPath C:\luvr

powercfg /change standby-timeout-ac 0
powercfg /change hibernate-timeout-ac 0

Write-Host 'Done. Log out and back in (or reboot) so that PATH changes apply to ssh sessions.'
