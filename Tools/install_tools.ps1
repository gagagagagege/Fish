# Installs the external profiling tools used by Fish diagnostics.
# ASCII only: PowerShell 5.1 reads .ps1 as ANSI.
#
#   powershell.exe -ExecutionPolicy Bypass -File Tools\install_tools.ps1
#
# Tracy version must match the client vendored in Fish/vendor/tracy (0.14.1).
# RenderDoc is portable: the zip is extracted, nothing is registered system-wide.

$ErrorActionPreference = "Stop"

$downloads = Join-Path $PSScriptRoot "_downloads"
$tracyDir = Join-Path $PSScriptRoot "tracy"
$renderDocDir = Join-Path $PSScriptRoot "renderdoc"

New-Item -ItemType Directory -Force $downloads | Out-Null

$tracyUrl = "https://github.com/wolfpld/tracy/releases/download/v0.14.1/windows-0.14.1.zip"
$tracyZip = Join-Path $downloads "windows-0.14.1.zip"
if (-not (Test-Path $tracyZip)) {
    Write-Output "downloading Tracy 0.14.1"
    Invoke-WebRequest -Uri $tracyUrl -OutFile $tracyZip
}
if (-not (Test-Path (Join-Path $tracyDir "tracy-profiler.exe"))) {
    Write-Output "extracting Tracy"
    New-Item -ItemType Directory -Force $tracyDir | Out-Null
    Expand-Archive -Path $tracyZip -DestinationPath $tracyDir -Force
}

$renderDocUrl = "https://renderdoc.org/stable/1.47/RenderDoc_1.47_64.zip"
$renderDocZip = Join-Path $downloads "RenderDoc_1.47_64.zip"
if (-not (Test-Path $renderDocZip)) {
    Write-Output "downloading RenderDoc 1.47"
    Invoke-WebRequest -Uri $renderDocUrl -OutFile $renderDocZip
}
if (-not (Test-Path (Join-Path $renderDocDir "renderdoccmd.exe"))) {
    Write-Output "extracting RenderDoc"
    New-Item -ItemType Directory -Force $renderDocDir | Out-Null
    Expand-Archive -Path $renderDocZip -DestinationPath $renderDocDir -Force

    # The zip contains one versioned folder; flatten it so paths are stable.
    $inner = Get-ChildItem $renderDocDir -Directory | Select-Object -First 1
    if ($inner -and -not (Test-Path (Join-Path $renderDocDir "renderdoccmd.exe"))) {
        Move-Item (Join-Path $inner.FullName "*") $renderDocDir
        Remove-Item $inner.FullName
    }
}

Write-Output ("tracy-profiler: " + (Join-Path $tracyDir "tracy-profiler.exe"))
Write-Output ("tracy-capture:  " + (Join-Path $tracyDir "tracy-capture.exe"))
Write-Output ("renderdoccmd:   " + (Join-Path $renderDocDir "renderdoccmd.exe"))
