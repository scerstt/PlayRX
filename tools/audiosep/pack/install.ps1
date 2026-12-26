param([switch]$Quiet, [switch]$Force)
$ErrorActionPreference = 'Stop'

$title = 'Play RX AudioSep GPU Pack'
$target = Join-Path $env:APPDATA 'Play RX\audiosep'
$payload = Join-Path $PSScriptRoot 'payload'

function Show-Message([string]$text) {
    if ($Quiet) { Write-Host $text; return }
    try {
        Add-Type -AssemblyName System.Windows.Forms
        [System.Windows.Forms.MessageBox]::Show($text, $title) | Out-Null
    } catch {
        Write-Host $text
    }
}

function Stop-AudioSepSidecar {
    # Stop only the local AudioSep sidecar that listens on its dedicated loopback port and lives under the pack.
    try {
        $connections = Get-NetTCPConnection -LocalPort 17666 -State Listen -ErrorAction SilentlyContinue
        foreach ($c in @($connections)) {
            try {
                $proc = Get-CimInstance Win32_Process -Filter "ProcessId=$($c.OwningProcess)" -ErrorAction SilentlyContinue
                if ($proc -and $proc.ExecutablePath -and ($proc.ExecutablePath -like '*\audiosep\python\python*.exe')) {
                    Stop-Process -Id $c.OwningProcess -Force -ErrorAction SilentlyContinue
                    Start-Sleep -Milliseconds 800
                }
            } catch { }
        }
    } catch { }
}

try {
    Write-Host ''
    Write-Host "  $title"
    Write-Host '  -------------------------------'
    Write-Host '  Installing the local GPU AudioSep runtime...'

    if ((-not $Force) -and (Get-Process -Name 'PlayRX' -ErrorAction SilentlyContinue)) {
        Show-Message "Please close Play RX first, then run this installer again.`r`n`r`nThe Play RX AudioSep GPU Pack needs to replace the runtime files that Play RX may be using." 'Warning'
        exit 1
    }
    if (-not (Test-Path -LiteralPath $payload)) {
        throw "The extracted payload folder was not found: $payload"
    }

    Stop-AudioSepSidecar

    if (Test-Path -LiteralPath $target) {
        Write-Host "  Removing the previous runtime at $target ..."
        Remove-Item -LiteralPath $target -Recurse -Force -ErrorAction Stop
    }
    New-Item -ItemType Directory -Force -Path $target | Out-Null

    Write-Host '  Moving the runtime into place (same-volume moves are fast)...'
    $n = 0
    foreach ($item in Get-ChildItem -LiteralPath $payload -Force) {
        Move-Item -LiteralPath $item.FullName -Destination (Join-Path $target $item.Name) -Force -ErrorAction Stop
        $n++
    }
    Write-Host "  Moved $n top-level items to $target"

    $uninstallCmd = Join-Path $target 'Uninstall.cmd'
    $uninstallPs1 = Join-Path $target 'Uninstall-AudioSepGPU.ps1'
    if (-not (Test-Path -LiteralPath $uninstallCmd)) {
        Write-Warning "Uninstall.cmd was not found in the payload; creating the uninstall command."
        Set-Content -LiteralPath $uninstallCmd -Encoding ASCII -Value '@echo off', 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Uninstall-AudioSepGPU.ps1"'
    }

    $total = (Get-ChildItem -LiteralPath $target -Recurse -File | Measure-Object Length -Sum).Sum
    $sizeKB = [int][Math]::Min(4000000000.0, [Math]::Round($total / 1024.0))
    $key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PlayRX-AudioSep-GPU-Pack'
    New-Item -Path $key -Force | Out-Null
    Set-ItemProperty -Path $key -Name 'DisplayName' -Value $title
    Set-ItemProperty -Path $key -Name 'DisplayVersion' -Value '1.0.0'
    Set-ItemProperty -Path $key -Name 'Publisher' -Value 'Play RX'
    Set-ItemProperty -Path $key -Name 'InstallLocation' -Value $target
    Set-ItemProperty -Path $key -Name 'UninstallString' -Value ('"' + $uninstallCmd + '"')
    Set-ItemProperty -Path $key -Name 'DisplayIcon' -Value (Join-Path $target 'python\python.exe')
    New-ItemProperty -Path $key -Name 'EstimatedSize' -Value $sizeKB -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $key -Name 'NoModify' -Value 1 -PropertyType DWord -Force | Out-Null
    New-ItemProperty -Path $key -Name 'NoRepair' -Value 1 -PropertyType DWord -Force | Out-Null

    Write-Host ''
    Write-Host "  Done. Installed to: $target"
    Write-Host '  Open Play RX: Settings -> 音频 -> AI 降噪 / 通用分离 -> AudioSep（本地 GPU·实验）.  '
    Write-Host '  The main Play RX installer is not changed by this pack.'
    Show-Message "Play RX AudioSep GPU Pack is installed.`r`n`r`nIn Play RX open Settings -> 音频 -> AI 降噪 / 通用分离 and choose AudioSep（本地 GPU·实验）.`r`n`r`nFirst use loads the model for about 7 seconds, then warms up for about 1 second.`r`n`r`nDisk: about 5.5 GB. Uninstall from Windows Settings > Apps." 
    exit 0
} catch {
    $msg = "Installation failed:`r`n`r`n" + $_.Exception.Message
    Write-Host $msg
    Show-Message $msg
    exit 1
}
