# Northstar GUI Headless Snapshot 示例（零 SDL3）

演示如何不创建任何系统窗口、不链接 SDL3，直接将 Northstar 嵌入为离屏 HTML/CSS/JS 渲染引擎，并完成：

- 内存 HTML 加载（`ns_gui_headless_set_html`）
- 合成鼠标点击 + UTF-8 文本输入直注（`ns_gui_headless_inject_*`）
- 同进程光标/滚动状态探测（零 JS 往返）
- 导出 PNG 快照（`ns_gui_headless_snapshot_png`）

## 构建与运行（Windows）

先导出 SDK：

```bat
python scripts/build.py --target=offline --arch=x64 --export-sdk
```

然后编译并运行本示例（同时产出 C11 `headless-snapshot` 与 C++17 `headless-snapshot-cpp`）：

```bat
cd examples\sdk-headless-snapshot
build.bat x64
build\headless-snapshot.exe build\out-c.png
build\headless-snapshot-cpp.exe build\out-cpp.png
```

## 构建与运行（CMake，Windows / Linux）

```bash
cmake -S examples/sdk-headless-snapshot -B examples/sdk-headless-snapshot/build
cmake --build examples/sdk-headless-snapshot/build
```
