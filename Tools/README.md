# 诊断工具

由 `install_tools.ps1` 下载并解压,二进制不进 git(`.gitignore` 已排除 `Tools/tracy/`、
`Tools/renderdoc/`、`Tools/nsight-graphics/`、`Tools/nsight-systems/`、`Tools/_downloads/`)。

| 文件 | 用途 |
|---|---|
| `install_tools.ps1` | 下载 Tracy 0.14.1、RenderDoc 1.47、Nsight Graphics 2026.4.0、Nsight Systems 2026.6.1,可重复执行 |
| `capture_tracy.ps1` | 起 `tracy-capture` → 跑 Playground → 导出 CSV |
| `run_with_renderdoc.ps1` | 带 RenderDoc Vulkan layer 启动 Playground,可选抓帧/截图 |

Nsight 两个工具是 MSI,脚本用 `msiexec /a` 解到 `Tools/nsight-*/` 并拍平目录:

- Nsight Graphics:`Tools/nsight-graphics/host/windows-desktop-nomad-x64/ngfx-ui.exe`(GUI)、`ngfx.exe`(CLI)
- Nsight Systems:`Tools/nsight-systems/host-windows-x64/nsys-ui.exe`(GUI)、`target-windows-x64/nsys.exe`(CLI)

```bash
powershell.exe -ExecutionPolicy Bypass -File Tools\install_tools.ps1
powershell.exe -ExecutionPolicy Bypass -File Tools\capture_tracy.ps1 -Seconds 5
powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1 -CaptureFrame 100
```

Tracy 版本必须和 `Fish/vendor/tracy` 的客户端一致。RenderDoc 是 portable 包,
Vulkan layer 没写注册表;`run_with_renderdoc.ps1` 用进程级环境变量加载它。
细节见 `MarkDown/DIAGNOSTICS.md`。
