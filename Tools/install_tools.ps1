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

# Nsight tools ship as MSI. Administrative install (/a) extracts without
# touching the registry; the nested ProgramFiles64Folder tree is flattened so
# paths stay stable like the RenderDoc zip.
$nsightGraphicsDir = Join-Path $PSScriptRoot "nsight-graphics"
$nsightSystemsDir  = Join-Path $PSScriptRoot "nsight-systems"

function Install-NsightMsi {
    param([string]$Name, [string]$Url, [string]$MsiPath, [string]$DestDir,
          [string]$InnerPattern, [string]$ProbeRel)
    if (-not (Test-Path $MsiPath)) {
        Write-Output ("downloading " + $Name)
        Invoke-WebRequest -Uri $Url -OutFile $MsiPath
    }
    $probe = Join-Path $DestDir $ProbeRel
    if (Test-Path $probe) { return }
    Write-Output ("extracting " + $Name)
    New-Item -ItemType Directory -Force $DestDir | Out-Null
    $p = Start-Process msiexec.exe -ArgumentList "/a","`"$MsiPath`"","/qn","TARGETDIR=`"$DestDir`"" -Wait -PassThru
    if ($p.ExitCode -ne 0) { throw ($Name + " msiexec /a failed: " + $p.ExitCode) }
    $inner = Get-ChildItem -Path $DestDir -Directory -Recurse |
        Where-Object { $_.Name -like $InnerPattern } | Select-Object -First 1
    if ($inner) {
        Get-ChildItem -Path $inner.FullName -Force | Move-Item -Destination $DestDir -Force
        Remove-Item -Path (Join-Path $DestDir "ProgramFiles64Folder") -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item -Path (Join-Path $DestDir "System") -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item -Path (Join-Path $DestDir "System64") -Recurse -Force -ErrorAction SilentlyContinue
        Get-ChildItem -Path $DestDir -Filter *.msi | Remove-Item -Force -ErrorAction SilentlyContinue
    }
    if (-not (Test-Path $probe)) { throw ($Name + " extraction failed, missing " + $probe) }
}

$nsightGraphicsUrl = "https://developer.nvidia.com/downloads/assets/tools/secure/nsight-graphics/2026_4_0/windows_x64/nvidia_nsight_graphics_2026.4.0.26300-windows_x64.msi"
$nsightGraphicsMsi = Join-Path $downloads "NsightGraphics-2026.4.0.26300-windows_x64.msi"
Install-NsightMsi -Name "Nsight Graphics 2026.4.0" -Url $nsightGraphicsUrl -MsiPath $nsightGraphicsMsi `
    -DestDir $nsightGraphicsDir -InnerPattern "Nsight Graphics *" `
    -ProbeRel "host\windows-desktop-nomad-x64\ngfx.exe"

$nsightSystemsUrl = "https://developer.nvidia.com/downloads/assets/tools/secure/nsight-systems/2026_6/nsightsystems-2026.6.1.251-39333969.msi"
$nsightSystemsMsi = Join-Path $downloads "NsightSystems-2026.6.1.251-39333969.msi"
Install-NsightMsi -Name "Nsight Systems 2026.6.1" -Url $nsightSystemsUrl -MsiPath $nsightSystemsMsi `
    -DestDir $nsightSystemsDir -InnerPattern "Nsight Systems *" `
    -ProbeRel "host-windows-x64\nsys-ui.exe"

Write-Output ("ngfx-ui:       " + (Join-Path $nsightGraphicsDir "host\windows-desktop-nomad-x64\ngfx-ui.exe"))
Write-Output ("ngfx:          " + (Join-Path $nsightGraphicsDir "host\windows-desktop-nomad-x64\ngfx.exe"))
Write-Output ("nsys-ui:       " + (Join-Path $nsightSystemsDir "host-windows-x64\nsys-ui.exe"))
Write-Output ("nsys:          " + (Join-Path $nsightSystemsDir "target-windows-x64\nsys.exe"))
