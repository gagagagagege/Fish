# Launches Playground with RenderDoc's Vulkan layer enabled.
# ASCII only: PowerShell 5.1 reads .ps1 as ANSI.
#
#   powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1
#   powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1 -CaptureFrame 100
#   powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1 -ScreenshotFrame 200
#
# The portable RenderDoc zip does not register its Vulkan layer. Setting
# VK_INSTANCE_LAYERS/VK_LAYER_PATH loads it for this process only, no admin needed.
# VK_LAYER_PATH must include the Vulkan SDK too, otherwise the validation layer
# (also found through VK_LAYER_PATH once it is set) disappears and the app aborts.

param(
    [int]$CaptureFrame = 0,
    [int]$ScreenshotFrame = 0,
    [string]$VulkanSdkBin = "D:\Vulkan_SDK\Bin"
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$renderdocDir = Join-Path $PSScriptRoot "renderdoc"
$exe = Join-Path $root "build\bin\DEBUG\Playground.exe"

if (-not (Test-Path (Join-Path $renderdocDir "renderdoc.json"))) {
    throw "RenderDoc not installed. Run Tools\install_tools.ps1 first."
}
if (-not (Test-Path (Join-Path $VulkanSdkBin "VkLayer_khronos_validation.json"))) {
    throw "Validation layer manifest not found in $VulkanSdkBin. Pass -VulkanSdkBin <path>."
}
if (-not (Test-Path $exe)) {
    throw "Playground.exe not built: $exe"
}

$env:ENABLE_VULKAN_RENDERDOC_CAPTURE = "1"
$env:VK_INSTANCE_LAYERS = "VK_LAYER_RENDERDOC_Capture"
$env:VK_LAYER_PATH = "$renderdocDir;$VulkanSdkBin"
if ($CaptureFrame -gt 0) { $env:FS_DIAG_CAPTURE_FRAME = "$CaptureFrame" }
if ($ScreenshotFrame -gt 0) { $env:FS_DIAG_SCREENSHOT_FRAME = "$ScreenshotFrame" }

Write-Output "Launching $exe under RenderDoc"
Write-Output "Close the window when done."

$p = Start-Process -FilePath $exe -WorkingDirectory $root -PassThru
$p.WaitForExit()

$latest = Get-ChildItem (Join-Path $root "out\diagnostics") -Directory |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($latest) {
    Write-Output ("diagnostics: " + $latest.FullName)
}
