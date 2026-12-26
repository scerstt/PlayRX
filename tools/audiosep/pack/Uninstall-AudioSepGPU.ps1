param([switch]$Quiet)
$ErrorActionPreference = 'Stop'
$title = 'Play RX AudioSep GPU Pack'
$target = Split-Path -Parent $MyInvocation.MyCommand.Path

function Show-Message([string]$text) {
    if ($Quiet) { Write-Host $text; return }
    try {
        Add-Type -AssemblyName System.Windows.Forms
        [System.Windows.Forms.MessageBox]::Show($text, $title) | Out-Null
    } catch { Write-Host $text }
}

try {
    $answer = 6
    if ($Quiet) { $answer = 6 } else { try {
        Add-Type -AssemblyName System.Windows.Forms
        $answer = [System.Windows.Forms.MessageBox]::Show("Remove the Play RX AudioSep GPU Pack?`r`n`r`nThis deletes the local GPU runtime. Play RX, its settings and the background-noise profile stay untouched.", $title, [System.Windows.Forms.MessageBoxButtons]::YesNo, [System.Windows.Forms.MessageBoxIcon]::Question)
    } catch { $answer = 6 } }
    if ($answer -ne 6) { exit 0 }

    # Stop only the AudioSep sidecar using this runtime, never unrelated Python programs.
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

    Set-Location $env:TEMP
    try { Remove-Item -LiteralPath $target -Recurse -Force -ErrorAction Stop }
    catch {
        # A just-stopped child can hold files for a moment. Retry once after a short wait.
        Start-Sleep -Milliseconds 800
        Remove-Item -LiteralPath $target -Recurse -Force -ErrorAction Stop
    }
    Remove-Item -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\PlayRX-AudioSep-GPU-Pack' -Recurse -Force -ErrorAction SilentlyContinue
    Show-Message "Play RX AudioSep GPU Pack has been removed.`r`n`r`nPlay RX and its settings / noise profile were not changed."
    exit 0
} catch {
    Show-Message ("Could not remove the Play RX AudioSep GPU Pack:`r`n`r`n" + $_.Exception.Message)
    exit 1
}
