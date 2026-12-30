**简体中文** | [English](README.en.md)

# Northstar GUI

基于 [Northstar](https://github.com/nordstjernen-web/northstar-web-browser) 的轻量跨平台 HTML/CSS/JS 桌面 GUI 容器与 C/C++17 SDK。

## 核心亮点

- **极小体积，7 平台 CI 全绿**：Windows x64 `11.46 MiB` / x86 `10.99 MiB` / ARM64 `10.14 MiB`（**0 第三方 DLL**）；Linux x64 `8.65 MiB` / ARM64 `9.03 MiB` 半静态（11 个系统 `DT_NEEDED`，`GLIBC <= 2.38`）；macOS ARM64 `7.05 MiB` / x64 `7.14 MiB`（自带重定位 `.app` 打包脚本）。
- **开箱即用，零构建也能跑**：不传参数自动加载同目录 `web/index.html` / `index.html` / `hello-ui/index.html`，找不到也会显示引导页。
- **全平台 SDK 与 FFI**：同时导出静态 `.a` 与共享库（Windows MSVC 兼容 `.dll`/`.lib`，Linux `.so`，macOS `.dylib`），附 C11 ABI + C++17 RAII、CMake / `pkg-config` 与零 SDL3 `headless` 库。
- **只读上游，好维护**：`upstream/` 保持只读 Git Submodule，适配全部收敛在 `overlay/` 与 2 个最小补丁中；支持可插拔 HTTP Provider（`system` / `none` / 自定义回调）和 `--watch` / `--dev` / `--eval=` / `--dump=` / `--repl`。

## 快速开始（三档入口）

### 1. 我只想写网页界面（无需编译器）

前往 [Releases](https://github.com/pivcc/northstar-gui/releases) 下载对应平台的 **`*-runtime`** 精简包，解压后：

```bash
# 直接双击 northstar-gui 即可自动打开 hello-ui/index.html
# 或指定你自己的 HTML 并开启热重载 + 控制台输出：
./northstar-gui path/to/index.html --dev
```

*(macOS 首次打开 ad-hoc 签名应用需执行：`xattr -dr com.apple.quarantine NorthstarGUI.app`。)*

### 2. 我要用 VS / CMake / FFI 集成 SDK（无需 MSYS2）

下载对应平台的 **`*-sdk`** 开发包：

- **Visual Studio / MSVC（Windows）**：直接链接 `sdk/lib/<arch>/northstar_gui_{sdk,headless}.lib` 并定义 `NS_GUI_USE_SHARED`（详见 `sdk-demo/`）。
- **CMake / `pkg-config` / Python / Rust / Go**：支持 `NorthstarGuiConfig.cmake`、`pkg-config` 以及共享库 `.dll` / `.so` / `.dylib`。

### 3. 我想从源码构建或裁剪引擎

```bash
git clone --recurse-submodules https://github.com/pivcc/northstar-gui.git
# 安装系统依赖后（见 docs/zh-CN/构建与命令行.md），一条命令完成准备、编译、门禁校验与 SDK 导出
python3 scripts/build.py --bootstrap --target=offline --verify --export-sdk
```

## 文档

- [`docs/README.md`](docs/README.md) — 双语文档总入口
- 简体中文：[`架构、状态与维护`](docs/zh-CN/%E6%9E%B6%E6%9E%84%E4%B8%8E%E7%BB%B4%E6%8A%A4.md) · [`构建与命令行`](docs/zh-CN/%E6%9E%84%E5%BB%BA%E4%B8%8E%E5%91%BD%E4%BB%A4%E8%A1%8C.md) · [`SDK 使用指南`](docs/zh-CN/SDK%E4%BD%BF%E7%94%A8%E6%8C%87%E5%8D%97.md)
- English：[`architecture`](docs/en/architecture.md) · [`building`](docs/en/building.md) · [`sdk-guide`](docs/en/sdk-guide.md)
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — 贡献约定

## 许可证

`GPL-3.0-or-later`（详见 [`LICENSE`](LICENSE) 与 [`THIRD-PARTY-LICENSES.md`](THIRD-PARTY-LICENSES.md)）。静态链接 SDK 的宿主须遵循 GPLv3；闭源宿主请通过独立进程 IPC 调用 `northstar-gui`。
