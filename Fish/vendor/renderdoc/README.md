# RenderDoc in-app API header

- 文件:`renderdoc_app.h`
- 来源:https://github.com/baldurk/renderdoc (`renderdoc/api/app/renderdoc_app.h`)
- 许可证:MIT,见文件头
- 只包含头文件。运行期通过 `renderdoc.dll` 的 `RENDERDOC_GetAPI` 取函数表;
  没有 RenderDoc 注入时 `Diagnostics::Capture` 全部是 no-op。
