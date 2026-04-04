# SSH port forward: local TCP -> lms-server on remote host (where ./lms-server listens on RemotePort).
# WPF client: Server=127.0.0.1, Port=LocalPort (defaults 8766).
#
# Usage (from repo root, in PowerShell):
#   .\scripts\start-lms-tunnel.ps1
#   .\scripts\start-lms-tunnel.ps1 -RemoteUser "p24" -RemoteHost "povt-dev1"
#   .\scripts\start-lms-tunnel.ps1 -NewWindow    # ssh in a separate window, this script exits
#
# Requires: OpenSSH client (ssh) in PATH — built into Windows 10/11.

param(
    [string]$RemoteUser = "p24",
    [string]$RemoteHost = "povt-cluster.tstu.tver.ru",
    [int]$SshPort = 22122,
    [int]$LocalPort = 8766,
    [int]$RemotePort = 8766,
    [string]$RemoteBind = "127.0.0.1",
    [switch]$NewWindow,
    [string]$ClientExe = ""
)

$ErrorActionPreference = "Stop"

$forward = "${LocalPort}:${RemoteBind}:${RemotePort}"
$remote = "${RemoteUser}@${RemoteHost}"

Write-Host "LMS SSH tunnel"
Write-Host "  Local:  127.0.0.1:${LocalPort}"
Write-Host "  Remote: ${RemoteBind}:${RemotePort} on ${remote}"
Write-Host "  WPF:    set Server=127.0.0.1 , Port=${LocalPort}"
Write-Host ""
Write-Host "Command: ssh -p $SshPort -N -L ${forward} ${remote}"
Write-Host "Keep the ssh session running while using the client."
Write-Host ""

if ($NewWindow) {
    Start-Process -FilePath "ssh" -ArgumentList @("-p", "$SshPort", "-N", "-L", $forward, $remote) -WindowStyle Normal
    Write-Host "Started ssh in a new window. Enter password there if prompted."
    if ($ClientExe -ne "") {
        if (Test-Path $ClientExe) {
            Start-Sleep -Seconds 3
            Start-Process -FilePath $ClientExe
        }
        else {
            Write-Warning "ClientExe not found: $ClientExe"
        }
    }
    exit 0
}

# Foreground: blocks until ssh exits (Ctrl+C or connection drop)
& ssh -p $SshPort -N -L $forward $remote
