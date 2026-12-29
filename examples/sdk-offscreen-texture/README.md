# Northstar GUI Offscreen Texture 示例（零 SDL3）

演示游戏引擎 / 视频合成器常见的帧缓冲消费循环：

1. 创建零 SDL3 无头渲染实例（`ns_gui_headless_create`）
2. 消费 `NsGuiHeadlessFrame`（BGRA8888 + 跨帧合并 `damage_rects[]`）
3. 连续更新 DOM 并检查脏区矩形与 `ns_gui_headless_is_idle()`

## 构建与运行（Windows）

```bat
python scripts/build.py --target=offline --arch=x64 --export-sdk
cd examples\sdk-offscreen-texture
build.bat x64
build\offscreen-texture.exe
build\offscreen-texture-cpp.exe
```

## 构建与运行（CMake，Windows / Linux，同时产出 C11 与 C++17 目标）

```bash
cmake -S examples/sdk-offscreen-texture -B examples/sdk-offscreen-texture/build
cmake --build examples/sdk-offscreen-texture/build
```
