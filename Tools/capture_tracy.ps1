# Records a Tracy trace from Playground and exports zone statistics to CSV.
# ASCII only: PowerShell 5.1 reads .ps1 as ANSI.
#
#   powershell.exe -ExecutionPolicy Bypass -File Tools\capture_tracy.ps1
#   powershell.exe -ExecutionPolicy Bypass -File Tools\capture_tracy.ps1 -Seconds 10
#
# The client uses TRACY_ON_DEMAND, so tracy-capture must be listening first.

param(
    [int]$Seconds = 5,
    [string]$Output = "out\tracy.tracy"
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$tracyDir = Join-Path $PSScriptRoot "tracy"
$captureExe = Join-Path $tracyDir "tracy-capture.exe"
$exportExe = Join-Path $tracyDir "tracy-csvexport.exe"
$appExe = Join-Path $root "build\bin\DEBUG\Playground.exe"

if (-not (Test-Path $captureExe)) {
    throw "Tracy not installed. Run Tools\install_tools.ps1 first."
}
if (-not (Test-Path $appExe)) {
    throw "Playground.exe not built: $appExe"
}

$tracePath = Join-Path $root $Output
$csvPath = [System.IO.Path]::ChangeExtension($tracePath, ".csv")
New-Item -ItemType Directory -Force (Split-Path -Parent $tracePath) | Out-Null

$capture = Start-Process -FilePath $captureExe `
    -ArgumentList @("-o", $tracePath, "-s", "$Seconds") `
    -WorkingDirectory $root -PassThru -NoNewWindow

Start-Sleep -Seconds 2

$app = Start-Process -FilePath $appExe -WorkingDirectory $root -PassThru
Start-Sleep -Seconds ($Seconds + 2)
if (-not $app.HasExited) {
    $app.CloseMainWindow() | Out-Null
    $app.WaitForExit(20000) | Out-Null
}

$capture.WaitForExit(20000) | Out-Null

if (-not (Test-Path $tracePath)) {
    throw "Trace was not written: $tracePath"
}

& $exportExe $tracePath | Out-File -FilePath $csvPath -Encoding ascii
Write-Output ("trace: " + $tracePath)
Write-Output ("csv:   " + $csvPath)
