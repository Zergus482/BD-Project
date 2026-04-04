# Diagnostika: PC -> TCP LMS server (ne PostgreSQL).
# Zapusk: powershell -File .\scripts\diagnose-lms-connection.ps1
# S parametrami: -LmsHost "192.168.x.x" -LmsPort 8766

param(
    [string]$LmsHost = "povt-dev1",
    [int]$LmsPort = 8766,
    [string]$DbHost = "povt-cluster.tstu.tver.ru",
    [int]$DbPort = 5432
)

$ErrorActionPreference = "Continue"

function Test-DnsName {
    param([string]$Name)
    Write-Host ""
    Write-Host "--- DNS: $Name ---"
    try {
        $r = Resolve-DnsName -Name $Name -ErrorAction Stop
        $r | Format-Table -AutoSize
        return $true
    }
    catch {
        Write-Host "FAIL: DNS not resolved on this PC: $($_.Exception.Message)"
        return $false
    }
}

function Test-TcpPortOpen {
    param([string]$ComputerName, [int]$Port)
    Write-Host ""
    Write-Host "--- TCP: ${ComputerName}:${Port} ---"
    $t = Test-NetConnection -ComputerName $ComputerName -Port $Port -WarningAction Continue 2>&1
    if ($t.TcpTestSucceeded) {
        Write-Host "OK: TCP accepted something is listening on port."
    }
    else {
        Write-Host "FAIL: TCP connect failed."
        if ($t.NameResolutionSucceeded -eq $false) {
            Write-Host "  Hint: DNS failed - use IP, VPN, or hosts file."
        }
        elseif ($null -ne $t.RemoteAddress) {
            Write-Host "  Host resolves to $($t.RemoteAddress) but port $Port is closed or filtered."
        }
    }
    $t | Select-Object ComputerName, RemoteAddress, NameResolutionSucceeded, TcpTestSucceeded, PingSucceeded | Format-List
}

Write-Host "========== LMS network check from this machine =========="
Write-Host "Client must reach the host where ./lms-server runs (TCP)."
Write-Host "The host=... in server DB string is PostgreSQL only, not WPF target."
Write-Host ""

Test-DnsName -Name $LmsHost | Out-Null
Test-TcpPortOpen -ComputerName $LmsHost -Port $LmsPort

Write-Host ""
Write-Host "--- Compare: PostgreSQL host (5432 often open if DB exposed) ---"
Test-DnsName -Name $DbHost | Out-Null
Test-TcpPortOpen -ComputerName $DbHost -Port $DbPort

Write-Host ""
Write-Host "--- If dev hostname does not resolve from home PC ---"
Write-Host "  1) On Linux server: ip -4 addr   or   hostname -I"
Write-Host "  2) Put that IP in WPF Server field; re-run script: -LmsHost <IP>"
Write-Host "  3) If IP is private and unreachable from internet: university VPN or SSH tunnel:"
Write-Host "     ssh -L 8766:127.0.0.1:8766 USER@povt-dev1"
Write-Host "     then WPF Server=127.0.0.1 Port=8766"
Write-Host ""
Write-Host "========== end =========="
