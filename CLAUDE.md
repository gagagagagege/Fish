# 协作须知

> 建立于 2026-09-17,最后更新 2026-12-14。
> 本文件每次会话开始时自动加载。
>
> 2026-09-19 之前 Fish 和 `D:\vulkan_project` 各有一份,内容 90% 相同、各写各的第三节。
> 结果两边串了:Fish 这份的第三节写的是 vulkan_project 的构建方式,照着做会在
> 不存在的路径上找东西。**现在只保留这一份**,`D:\vulkan_project\CLAUDE.md` 只剩一个指路牌。

## 二、动手之前

**每一项改动先和用户确认内容,确认之后再改代码。**

确认内容至少包括:

- 改哪个文件、函数或行;
- 改完后的行为;
- 参数或常量的具体值;
- 预期的画面或数字变化。

没确认之前只读,不改;一次确认只覆盖这一项。

## 三、这个仓库的机制

> 本节覆盖**两个可构建目录**:`D:\Fish`(引擎)和 `D:\vulkan_project`(保留的原型)。
> 后者已经不是开发现场,但还留着一份能独立跑的历史版本。

### A. `D:\Fish` —— 引擎

#### 构建

```bash
cmake -S . -B build          # 增删 Fish/src/ 下的文件后【必须】重跑
cmake --build build --config Debug
```

`CMakeLists.txt:61` 用的是
`file(GLOB_RECURSE FISH_SOURCES "Fish/src/*.h" "Fish/src/*.cpp")`,**没有 `CONFIGURE_DEPENDS`**。
不重跑 configure 会得到"无法打开源文件"这类误导性报错。

**C++ 标准是 20**(`CMakeLists.txt:8`)。2026-09-19 从 17 提上来的,因为搬进来的
Vulkan 后端按 20 写的。Fish 原有代码是 17,向下兼容,没改。

#### 运行

```bash
./build/bin/DEBUG/Playground.exe      # 工作目录必须是仓库根 D:\Fish
```

两个容易踩的点:

- **产物在 `build/bin/DEBUG/`,不是 `build/Debug`。** 目录名是 `TOUPPER(OUTPUTCONFIG)`
  之后再拼的(`CMakeLists.txt:15-20`)。
- **可执行文件叫 `Playground` 不叫 `Fish`。** Fish 编成静态库,窗口和主循环在 `Playground/`。

**工作目录必须是仓库根。** `Playground.cpp:107-109` 读的是
`Playground/assets/textures/*.png` 这种仓库根相对路径。CMake 给 VS 调试器也设了
`VS_DEBUGGER_WORKING_DIRECTORY = ${CMAKE_CURRENT_SOURCE_DIR}`(`CMakeLists.txt:111-113`)。

#### `Fish/src/Platform/Vulkan/` —— 从 vulkan_project 搬来的后端

2026-09-19 从 `D:\vulkan_project/src/` **原样拷贝**进来(不是 subtree,历史没跟过来;
历史在 `D:\vulkan_project` 和 GitHub 的 `gagagagagege/vulkanAPI`)。

- **除 `TriangleApp` 外,所有文件都加了 `Vulkan` 前缀**(`Buffer` → `VulkanBuffer`,
  `texture` → `VulkanTexture`)。`main.cpp` → `VulkanMain.cpp`。
  **类名基本没改**,只有 `vkContext` 连类名一起变成了 `VulkanContext`。
- **`VulkanContext` 这个名字不换。**(2026-09-21 改。原先写的是「名字被占了,得另起」)
  它仍然是设备/队列/物理设备那个包装类,**不继承 `GraphicsContext`**。
  M2 是新建 `VulkanRendererAPI`,由它负责 instance、debugMessenger 和创建 `VulkanContext`。
- 它靠 `GLOB_RECURSE` 自动进 `Fish` 静态库,不需要在 CMakeLists 里单独列。
- **`TriangleApp.{h,cpp}` / `VulkanMain.cpp` 2026-09-21 已删**(原型的壳,逻辑收进 Fish)。
  剩下的后端代码**仍是死代码** —— 还没有任何东西 new 它们。接进 Fish 是 W3/W4 的事。
- 资产在 `Platform/Vulkan/{shaders,textures}`。`VulkanPipeline.cpp:9` 按**相对路径**读
  `shaders/slang.spv`,指的是工作目录 —— `CMakeLists.txt` 目前**没有**把它们拷到输出目录。

Vulkan 相关的编译定义集中在 `CMakeLists.txt` 的"Vulkan 后端"一段。其中
`VULKAN_HPP_HANDLE_ERROR_OUT_OF_DATE_AS_SUCCESS` 不能少,理由见第六节第 5 条。

> **缩进不一致**:`Platform/Vulkan/` 下是 **4 空格**,Fish 原有代码是 **tab**。
> 搬进来时没动,改那批文件时沿用 4 空格,别顺手全转。

### B. `D:\vulkan_project` —— 保留的原型

代码已经拷进 Fish 了,这个目录留着当历史版本,还能独立构建运行。

```bash
cd /d/vulkan_project
cmake -S . -B build          # 增删 src/ 下的文件后【必须】重跑
cmake --build build --config Debug
cd build/Debug && ./VulkanProject.exe     # 工作目录必须是 build/Debug
```

- 它**自带 `GLFW/` 和 `glm/`**(直接提交进 git 的 609 个文件),不走 submodule。
  两份经核对**逐字节一致**,和 Fish 的 `Fish/vendor/{GLFW,glm}` 是同一份。
- 它**自己的 `PLAN.md` 已删**(原先被 `.gitignore:31` 排除、注明"以 Fish 为准",
  留着只会再分叉一次)。要看计划看 `D:\Fish\PLAN.md`。
- 它的 `CLAUDE.md` 已换成指路牌。

### C. 两边差异对照表

| | `D:\Fish` | `D:\vulkan_project` |
|---|---|---|
| C++ 标准 | 20(`CMakeLists.txt:8`) | 20(`CMakeLists.txt:12`) |
| 产物 | `build/bin/DEBUG/Playground.exe` | `build/Debug/VulkanProject.exe` |
| 工作目录 | 仓库根 | 可执行文件所在目录 |
| 资源 | `Playground/assets/` + `Platform/Vulkan/{shaders,textures}` | `src/shaders`、`src/textures`,构建时拷到产物目录 |
| 第三方 | `Fish/vendor/` 走 submodule | `GLFW/`、`glm/` 直接提交 |
| 构建噪音 | `pwsh.exe`(见下) | `pwsh.exe`(见下) |

### 构建时的已知噪音

**两边都有,来源是 vcpkg,不是 Slang。**(2026-09-23 更正。原先写的是「只有 vulkan_project 有,
是它的 post-build 步骤(Slang 编译)调 PowerShell 7」—— 查了,两边的 `CMakeLists.txt` 里
都没有 `pwsh`,也都没有调 PowerShell 的 post-build。)

实际来源是 vcpkg 的 MSBuild 集成,长这样:

```
AppLocalFromInstalled:
  pwsh.exe -ExecutionPolicy Bypass ... -File "C:\vcpkg\scripts\buildsystems\msbuild\applocal.ps1" ...
  'pwsh.exe' 不是内部或外部命令...
  命令"..."已退出，代码为 9009。
  "C:\WINDOWS\System32\WindowsPowerShell\v1.0\powershell.exe" -ExecutionPolicy Bypass ... applocal.ps1 ...
```

**它先试 PowerShell 7(这台机器没装),失败后自动退回 `powershell.exe` 重跑一次。**
所以是**无害**的,只在目标真的要链接时才打印(`ZERO_CHECK` 之类的空转不打印)。
要确认每次链接都发生了,看有没有第二行 `powershell.exe`。

## 六、`vk::raii` 的坑

1. **复数类型是 `std::vector` 的子类,没有析构函数。**
   `vk::raii::CommandBuffers` / `vk::raii::DescriptorSets` 都是。
   "分配 1 个再 `std::move(...front())`"是安全套路 —— 被搬走的元素在 vector 里变成
   空句柄,临时对象析构时跳过它。
2. **`vk::raii::DescriptorSet` 的析构会真的调 `vkFreeDescriptorSets`。**
   `vulkan_raii.hpp` 里 `~DescriptorSet()` → `clear()`,而 `clear()` 里就是
   `vkFreeDescriptorSets(device, pool, 1, &set)`(头文件 :9702 / :9747 / :9751)。
   **所以 set 必须早于它所属的 `descriptorPool` 释放** —— 池先死,这条路就踩空句柄。
3. **`vk::raii::CommandBuffer` 的析构会 `vkFreeCommandBuffers`。**
   所以**命令缓冲必须早于 `commandPool` 释放** —— 持有它的成员(如 `Frames`)
   在 `TriangleApp` 里的声明位置是被约束的。
4. `vk::raii::CommandBuffer` 没有默认构造函数,但**有 `nullptr_t` 构造**,
   所以 `vk::raii::CommandBuffer x = nullptr;` 可以。
5. **`VULKAN_HPP_HANDLE_ERROR_OUT_OF_DATE_AS_SUCCESS` 不定义的话,
   `acquireNextImage` / `presentKHR` 遇到 `VK_ERROR_OUT_OF_DATE_KHR` 会抛异常,
   不是返回错误码。** 2026-09-18 前它从没定义过 → `drawFrame` 里那两个
   `if (result == eErrorOutOfDateKHR)` 一直是死代码,resize 直接杀进程。
   现在两边都定义了:Fish 在 `CMakeLists.txt` 的"Vulkan 后端"一段,
   vulkan_project 在 `CMakeLists.txt:82`。
   (出处:`vulkan_raii.hpp` :19218 acquire / :19230 present 的 `#if` 分支)

> `BUFFER_REFACTOR_TODO.md` 第八节还有 3 条更早的教训(编辑器没保存导致读旧文件、
> 改名时词边界搜索漏掉限定用法、间歇性问题必须多采样),继续有效。
