# Tracy (vendored)

- 版本:v0.14.1
- 来源:https://github.com/wolfpld/tracy
- 许可证:BSD-3-Clause,见 `LICENSE`
- 只保留了 `public/`(客户端)。Tracy 的 profiler / server / capture 工具不在这里,
  要抓 CPU 数据请单独运行 Tracy 程序并连接到本进程。
- `CMakeLists.txt` 直接编译 `public/TracyClient.cpp` 成静态库 `TracyClient`,
  不引入 Tracy 自己的 CMake 配置。
