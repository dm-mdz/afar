# Afar · Host 端（macOS / Windows / Linux · v0.6.3）

<p align="center">
  <strong>让吃灰的 iPad，1 分钟变成你的 Mac + Windows + Linux 超低延迟触控副屏与无线麦克风</strong><br>
  <sub>完全免费 · 无订阅 · 无广告 · 不限同一 Apple 账号 · 零云端纯局域网/USB 直连 · Apache-2.0 三端开源宿主</sub>
</p>

<p align="center">
  <a href="https://apps.apple.com/app/id6834720178"><img src="https://img.shields.io/badge/App%20Store-Free%20(iPadOS%2027+)-111111?style=for-the-badge&logo=apple&logoColor=FFE45C" alt="App Store"></a>
  <a href="https://github.com/dm-mdz/afar/releases/latest"><img src="https://img.shields.io/github/v/release/dm-mdz/afar?style=for-the-badge&color=FFE45C&labelColor=111111" alt="Latest Release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0-111111?style=for-the-badge" alt="Apache-2.0"></a>
</p>

<p align="center">
  <img src="assets/showcase.png" alt="Afar 0.6.3 Real iPad UI — Wireless 60fps HEVC touch display & 48kHz wireless mic for macOS, Windows, and Linux" width="800">
</p>

<p align="center">
  <a href="#中文">中文介绍</a> · <a href="#english">English</a> · <a href="https://apps.apple.com/app/id6834720178">免费下载 iPad App</a> · <a href="https://github.com/dm-mdz/afar/releases/latest">下载 Mac / Windows / Linux 安装包</a>
</p>

---

## 中文

> **完全免费，零内购、零订阅、零云端追踪。** 做 Afar 的初衷很简单——让手边的 iPad 真正用起来，不再为副屏软件按年交订阅费。如果它帮到了你，欢迎点一个 **Star** 或在 App Store 留一句好评，这就是作者持续更新的最大动力。

### 3 步 1 分钟上手

1. **装电脑端**：在 [Releases](../../releases) 下载对应的 **macOS 安装包（已公证 `Afar-0.6.3.dmg`）**、**Windows 安装包** 或 **Linux `.deb` 安装包（Ubuntu Wayland）** 并运行；
2. **装 iPad 端**：在 [App Store](https://apps.apple.com/app/id6834720178) 免费下载 **Afar**；
3. **点一下开用**：同一 Wi-Fi 或插一根 USB-C 线，在 iPad 上输入一次性配对码，**1 秒连接变成触控副屏**。

<p align="center">
  <img src="assets/hero.jpg" alt="Steer your Mac, Windows, and Linux desktop wirelessly from bed with an iPad and voice input" width="760">
</p>

### 为什么选 Afar v0.6.3？（一表看懂差距）

| 能力 | **Afar v0.6.3（完全免费）** | Apple 原生随航（Sidecar） | 商业副屏软件（Duet / Luna 等） |
|---|---|---|---|
| 费用与订阅 | **完全免费、无广告、无内购** | 免费（仅限苹果生态） | 买断昂贵或按年付费订阅 |
| 支持电脑系统 | **macOS + Windows + Linux 三端通吃** | 仅 macOS | 部分跨平台（高阶功能多收费） |
| 账号与距离限制 | **不限 Apple 账号，局域网/USB-C 均可** | 必须同一 Apple 账户 + 10 米内 | 视产品而定，部分需注册云账号 |
| 不接显示器（无头主机） | **原生支持（Mac 虚拟屏 / Win 开源 `AfarVDD` / Linux Wayland 虚拟屏）** | 不稳定，常需买 HDMI 欺骗器 | 部分需购买专用硬件插头 |
| 双向声音 + 无线麦 | **支持（电脑声音下传 + iPad 变无线麦克风）** | 仅单向播放，不支持麦克风 | 多数不支持或高阶版收费 |
| 专业画板（原生随航） | **支持（Mac 端一键热切换原生随航）** | 原生支持 | 不支持 |
| 开源与隐私透明 | **三端宿主与虚拟驱动 Apache-2.0 开源，零云端** | 闭源 | 闭源 |

### v0.6.3 重磅升级亮点

- **一台 iPad 同时掌控 Mac + Windows + Linux（三端多机秒切）**：
  - 全面覆盖 **macOS**、**Windows 10/11** 与 **Linux（Ubuntu Wayland）** 原生宿主，统一交互体验；多台电脑在 iPad 首页一键直连、串流中 HUD 直接秒切，不用反复拔线配对。
- **不接显示器也能直接当主屏（三端虚拟屏 + 可视化摆位）**：
  - **macOS**：内置 HiDPI 虚拟屏、防休眠、镜像/扩展无缝切换与插回外接屏自动恢复。
  - **Windows**：自研并开源纯用户态虚拟显示驱动 **`AfarVDD`**（`driver/win/AfarVDD/`，UMDF2 + IddCx），支持多分辨率/高刷扩展屏、跨显卡镜像与可视化拖拽排布屏幕位置。
  - **Linux**：基于 Wayland（`xdg-desktop-portal` + PipeWire）原生提供虚拟扩展屏、镜像/扩展切换与可视化多屏排布，无需额外 HDMI 欺骗器。
- **实测级低延迟 + 超轻资源开销**：
  - `2360×1640@60fps` 原生 iPad 满屏硬件 HEVC 编码（macOS `ScreenCaptureKit + VideoToolbox` / Windows `DXGI + Media Foundation` / Linux `PipeWire + NVENC / VA-API`）。
  - 实测主机编码延迟约 **`10–14 ms`**，USB-C 端到端约 **`20–30 ms`**（5GHz Wi-Fi 约 **`25–38 ms`**）；活跃串流下整机 CPU 占用不到 **`1%`**，静态画面 GPU 近乎 **`0%`**，笔记本不发热、风扇不狂转。
- **双向 48kHz 加密音麦（iPad 变身电脑无线麦克风）**：
  - **听电脑声音**：低延迟 Opus 加密推流 + 静音省带宽，看剧刷课不断音。
  - **用 iPad 当麦克风（默认关闭、按需开启）**：开会、语音输入、和 AI 对话不用再戴领夹麦！macOS 走自研零 kext 纯用户态 `AfarMicDriver`；Windows 经 WASAPI 精准桥接官方虚拟声卡（如 VB-CABLE），绝不误走物理扬声器；Linux 原生通过 **PipeWire** 暴露虚拟麦克风节点，免装第三方声卡驱动。
- **像原生平板一样好用的桌面触控体验**：
  - **Windows & Linux 原生 10 指多点触控**：Windows 系统级多指注入 + Linux Wayland `libei` 原生多点触控与键鼠输入，支持任意上下左右多屏摆位坐标不偏移。
  - **Mac 空间语义分流 + 拖动穿透与边框磁吸缩放**：独创窗口四边 `22pt` 外扩磁吸抓手与标题栏直拖，v0.6.3 进一步修复复杂应用窗口拖动穿透与缩放边界问题，连 Chrome / Electron 重型窗口也能像原生应用一样单指拉边调大小，正文滑屏自带 60Hz 丝滑惯性。
  - **全仓 DFX 可观测诊断与三端稳定性加固**：统一 macOS / Windows / Linux 三端结构化运行诊断、链路丢包/延迟统计与异常自愈保护，长时串流与跨机切换更稳、排障更快。
  - **全套高频办公细节**：iPad 悬浮快捷胶囊（`Cmd/Ctrl` 组合键 + 退格等）、截图与文字剪贴板互传、HUD 电量一键固定常显、Apple Pencil 压感悬停、零蓝牙全输入并发，以及 Mac 端一键切换原生随航「画板模式」。

### 适合哪些人立刻用起来？

- **Mac mini / Linux 工作站 / 无头主机玩家**：不用买副屏或 HDMI 欺骗器，iPad 点一下直接开干；
- **Mac + Windows + Linux 多机办公/开发者**：一台 iPad 兼顾公司 Windows、开发机 Linux 和家里 Mac，切机只需 1 秒；
- **移动办公 / 咖啡厅 / 床上刷电脑**：把旧 iPad 盘活成高分触控扩展屏，附带双向声音和语音输入；
- **注重隐私的极客**：纯 C11 轻量核心，0 云端中转、0 账号登录、0 遥测，所有代码可自行审计与编译。

### 仓库内容与设备要求

本仓库包含 Afar `0.6.3` 的 **macOS + Windows + Linux 三端被控宿主常驻程序**（纯 C11 核心 + 轻量原生平台层，Apache-2.0 开源）、配套开源虚拟驱动（`driver/mac/AfarMicDriver/`、`driver/win/AfarVDD/`）、Linux `.deb` 与 `systemd --user` 打包脚本（`packaging/linux/`），以及 **零依赖 Apache-2.0 独立协议库**（`public/proto/af_direct_proto/`）。配套的 iPad 客户端以免费软件形式发布于 [App Store](https://apps.apple.com/app/id6834720178)（不开源，不在此仓库）。

| 设备 | 最低要求 |
|---|---|
| macOS 宿主机 | Apple 芯片，macOS 27 及以上 |
| Windows 宿主机 | Windows 10 / 11（64 位 x64），建议具备 HEVC 硬件编码 GPU |
| Linux 宿主机 | Ubuntu 24.04 LTS 及以上（Wayland 桌面 + PipeWire），建议具备 NVIDIA NVENC 或 Intel/AMD VA-API HEVC 硬件编码 GPU |
| iPad 客户端 | iPadOS 27 及以上（App Store 免费下载） |
| 连接方式 | 同一局域网 Wi-Fi 或 USB-C 有线直连（仅 macOS「画板」原生随航额外需要同一 Apple 账户与蓝牙/接力） |

### 权限与安全设计（按需最小授权、零云端）

- **零云端、零落盘录像/录音**：画面、音频与输入全部在你的局域网或 USB-C 直连完成，绝不经过第三方服务器。
- **5 把独立密钥全链路 AEAD 加密**：配对默认关闭，开启后 10 分钟内通过 **EC-JPAKE** + 证书 SHA-256 指纹完成绑定（错 5 次指数退避锁定）；每次会话现算主密钥并派生视频、输入、控制、音频下行、音频上行 5 把 HKDF-SHA256 子密钥，全程 **ChaCha20-Poly1305 AEAD** + 防重放窗加密；macOS 自动检测 Apple SecureInput 密码框状态，三端断线立即 `RELEASE_ALL`。
- **最小权限原则**：macOS 仅用画板模式无需屏幕录制与辅助功能权限；Linux 通过 Wayland `xdg-desktop-portal` 显式授权录屏与 `libei` 输入会话；日常模式、Windows 与 Linux 端均不需要蓝牙。完整说明见 [SECURITY.md](SECURITY.md) 与 [PRIVACY.md](PRIVACY.md)。

### 开发者：从源码编译（纯 C11，无 Rust 依赖）

全部第三方 C 依赖（`DM v3.5.1` 及其内嵌单份 `libuv 1.52.2`、`mbedTLS 3.6.8`、`llhttp 9.4.4`、`yyjson 0.13.0`、`monocypher 4.x`，以及 `opus / libopus 1.5.2` 与 `af_direct_proto`）均已去重并内嵌在 `public/` 下。

#### 1. macOS 宿主端
需要 Xcode 命令行工具、`cmake`（3.20+）与 `python3`：

```bash
python3 build.py check          # L0 静态门禁检查
python3 build.py build release  # 编译 Release 二进制（含 libuv / mbedTLS / opus）
./script/make-app.sh            # 生成 build/dist/Afar.app 和 Afar-0.6.3.dmg
```

- 无 Developer ID 证书时默认临时签名（ad-hoc）；有证书时支持 `./script/make-app.sh --sign "Developer ID Application: …" --notarize <keychain-profile>`（凭据不入仓）。
- 配置与日志：`~/Library/Application Support/Afar/config.json`（默认端口 `47911`）与 `agent.log`。

#### 2. Windows 宿主端
需要 Visual Studio 2022 Build Tools（MSVC C11 + Ninja）、`cmake`（3.20+）与 `python3`：

```powershell
python build.py check           # L0 静态门禁检查
python build.py build release   # 编译 build\release\afar-agent.exe
```

也可以在 VS 2022 x64 开发者命令行直接用标准 CMake 构建（开源导出树无 `test/` 时自动跳过测试目标）：

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target afar-agent
```

- 配置与日志：`%LOCALAPPDATA%\Afar\config.json`（默认端口 `47911`）与 `%LOCALAPPDATA%\Afar\agent.log`（支持 `AFAR_DATA_DIR` 覆盖）。

#### 3. Linux 宿主端（Ubuntu 24.04+ Wayland + NVENC / VA-API + PipeWire）
需要 `gcc`/`clang`、`cmake`（3.20+）、`ninja-build`、`pkg-config`、`python3`，以及 GTK4 / WebKitGTK 6.0 / PipeWire / Avahi / libei / VA-API / EGL 开发包：

```bash
sudo apt install build-essential cmake ninja-build pkg-config python3 \
  libgtk-4-dev libwebkitgtk-6.0-dev libpipewire-0.3-dev \
  libavahi-client-dev libei-dev libxkbcommon-dev \
  libva-dev libdrm-dev libegl-dev

python3 build.py check                    # L0 静态门禁检查
python3 build.py build release            # 编译 build/linux-release/afar-agent
./packaging/linux/build_deb.sh            # 打包 dist/afar-agent_0.6.3_amd64.deb
sudo apt install ./dist/afar-agent_0.6.3_amd64.deb
systemctl --user enable --now afar-agent.service
```

- 硬件编码自动探测 NVIDIA NVENC（动态加载运行时驱动）与 Intel/AMD VA-API，并经 PipeWire 捕获画面与系统音/虚拟麦。
- 配置与日志：`~/.local/share/Afar/config.json`（或 `$XDG_DATA_HOME/Afar`，默认端口 `47911`，支持 `AFAR_DATA_DIR` 覆盖）与 `agent.log`。

#### 4. Windows 虚拟显示器驱动 `AfarVDD`（可选）
`driver/win/AfarVDD/` 提供纯用户态 UMDF2 + IddCx 虚拟屏驱动，需 Windows 10/11 WDK（默认查找 `C:\Program Files (x86)\Windows Kits\10`，可通过 `-WdkRoot` 或 `AFAR_WDK_ROOT` 指定）：

```powershell
.\driver\win\AfarVDD\build_vdd.ps1
```

产物输出在 `build\vdd-pkg\`；本地测试机可按需运行 `.\driver\win\sign_dev_drivers.ps1` 做本机免费测试签名（默认不动 `bcdedit`）。

#### 5. Apache-2.0 独立协议库（`public/proto/af_direct_proto/`）
纯 C11、零外部依赖，完整定义 24B 视频帧头、HEVC `CONFIG`/HVCC、UDP 视频分片与 XOR FEC、32B 输入头与离散键鼠/触控/Pencil TLV，以及双向 Opus 音频帧，第三方客户端可按 Apache-2.0 直接复用。

### 关于 macOS 私有接口与许可证
- macOS 端随航、虚拟屏与部分显示模式使用了 Apple 未公开接口，集中隔离在 `src/plat/private/`，因此 Mac 端通过已公证 dmg 分发。
- Copyright 2026 MDZ。macOS、Windows 与 Linux 宿主程序、虚拟驱动与 `public/proto/af_direct_proto/` 统一采用 [Apache License 2.0](LICENSE)（第三方归属见 [NOTICE](NOTICE)）；「Afar」名称与图标为 MDZ 商标，修改后再发布请更换名称与图标。

---

## English

> **100% Free. No subscriptions, no in-app purchases, no ads, no cloud accounts.** Afar's macOS, Windows & Linux host agents, virtual drivers, and wire protocol library are open source under Apache-2.0, while the companion iPad app is distributed free on the App Store (closed source, not in this repo). If it saves you a subscription or revives an idle iPad, a GitHub **Star** or App Store review makes our day.

### Up and Running in 1 Minute

1. **Install the Host**: Grab the notarized macOS build (`Afar-0.6.3.dmg`), Windows installer, or Linux `.deb` package (Ubuntu Wayland) from [Releases](../../releases).
2. **Install the iPad App**: Download **Afar** free on the [App Store](https://apps.apple.com/app/id6834720178).
3. **Pair & Go**: Connect over the same Wi-Fi or a USB-C cable, enter the one-time pairing code, and tap to start.

### Why Afar v0.6.3?

| Feature | **Afar v0.6.3 (Free)** | Apple Sidecar | Paid Apps (Duet / Luna) |
|---|---|---|---|
| Price | **100% Free, no subscriptions** | Free (Apple-only) | Paid / Yearly subscription |
| Host OS | **macOS + Windows + Linux** | macOS only | Varies (often paywalled) |
| Account / Range | **Any Apple ID, LAN or USB-C** | Same Apple ID, ~10m | Often requires cloud login |
| Headless Support | **Built-in (Mac virtual display / open-source Win `AfarVDD` / Linux Wayland virtual display)** | Unreliable without dummy plug | Often needs hardware dongle |
| 2-Way Audio + Mic | **Yes (Host audio + iPad as wireless mic)** | Audio out only | Rare / paid tier |
| Native Sidecar Mode | **One-tap switch on macOS** | Native | No |
| Open Source & Privacy | **Apache-2.0 hosts & drivers (macOS/Win/Linux), zero cloud** | Closed | Closed |

### What's New & Highlights in v0.6.3

- **One iPad for macOS, Windows & Linux**: Native host agents for macOS, Windows 10/11, and Linux (Ubuntu Wayland + PipeWire) with one-tap host switching right from the iPad HUD.
- **Headless Virtual Displays Out of the Box**: Built-in HiDPI virtual display on macOS, our open-source pure-C11 user-mode UMDF2/IddCx driver **`AfarVDD`** (`driver/win/AfarVDD/`) on Windows, and native Wayland (`xdg-desktop-portal` + PipeWire) virtual displays on Linux—complete with visual multi-monitor arrangement and mirror/extend switching.
- **Ultra-Low Latency, Featherweight Overhead**: Hardware HEVC at native iPad resolution (`2360×1640@60fps`) via `ScreenCaptureKit + VideoToolbox` (macOS), `DXGI + Media Foundation` (Windows), and `PipeWire + NVENC / VA-API` (Linux)—~`10–14 ms` measured host encode latency (~`20–30 ms` glass-to-glass over USB-C, ~`25–38 ms` over 5GHz Wi-Fi), `< 1%` host CPU while streaming, and near-`0%` GPU on idle frames.
- **48kHz Encrypted 2-Way Audio & Wireless Mic (vendored `opus 1.5.2`)**: Stream system audio to your iPad and optionally turn your iPad into a wireless system microphone for Mac (`AfarMicDriver`, zero-kext CoreAudio plugin), Windows (WASAPI bridge to signed virtual audio cables like VB-CABLE), or Linux (native PipeWire virtual microphone node with no extra driver needed).
- **Desktop Touch That Actually Feels Good**: Native 10-finger multi-touch on Windows and Linux Wayland (`libei`), handling arbitrary multi-monitor coordinates cleanly; spatial touch engine on macOS with `22pt` magnetic window-edge resize handles, titlebar drag, v0.6.3 drag pass-through & edge-stability fixes, and 60Hz inertial scrolling; plus clipboard sync (text & screenshots), floating shortcut bar, pinned HUD battery pill, Apple Pencil hover/pressure, and one-tap macOS Sidecar ("Pro Draw").
- **Cross-Platform DFX Diagnostics & Stability**: Unified structured diagnostics, stream health telemetry, and recovery hardening across macOS, Windows, and Linux hosts for rock-solid long sessions and rapid troubleshooting.
- **Zero-Cloud Security**: Pure C11 core, zero telemetry, 10-minute opt-in EC-JPAKE pairing, TLS 1.3 leaf-cert pinning, and 5 per-session HKDF-SHA256 keys encrypting video, input, control, and bidirectional audio with ChaCha20-Poly1305 AEAD.

### Requirements & Build from Source

All C dependencies (`DM v3.5.1` with deduplicated `libuv 1.52.2`, `mbedTLS 3.6.8`, `llhttp 9.4.4`, `yyjson 0.13.0`, `monocypher 4.x`, plus `opus 1.5.2` and `af_direct_proto`) are vendored under `public/` (no Rust toolchain needed).

- **macOS Host** (Apple silicon, macOS 27+, Xcode CLT, `cmake` 3.20+, `python3`):
  ```bash
  python3 build.py check
  python3 build.py build release
  ./script/make-app.sh
  ```
- **Windows Host** (Windows 10/11 x64, VS 2022 Build Tools, `cmake` 3.20+, `python3`):
  ```powershell
  python build.py check
  python build.py build release
  # Or direct CMake from a VS 2022 x64 Developer Prompt:
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build --target afar-agent
  ```
- **Linux Host** (Ubuntu 24.04+ Wayland + PipeWire + NVENC/VA-API, `cmake` 3.20+, `ninja-build`, `pkg-config`, `python3`, plus GTK4 / WebKitGTK 6.0 / PipeWire / Avahi / libei / VA-API / EGL dev libraries):
  ```bash
  sudo apt install build-essential cmake ninja-build pkg-config python3 \
    libgtk-4-dev libwebkitgtk-6.0-dev libpipewire-0.3-dev \
    libavahi-client-dev libei-dev libxkbcommon-dev \
    libva-dev libdrm-dev libegl-dev

  python3 build.py check
  python3 build.py build release
  ./packaging/linux/build_deb.sh
  sudo apt install ./dist/afar-agent_0.6.3_amd64.deb
  systemctl --user enable --now afar-agent.service
  ```
- **Windows Virtual Display Driver (`AfarVDD`, optional, WDK required)**:
  ```powershell
  .\driver\win\AfarVDD\build_vdd.ps1
  ```
- **Standalone Apache-2.0 Wire Protocol (`public/proto/af_direct_proto/`)**: Zero-dependency pure C11 library covering video headers/FEC, input TLVs, and bidirectional Opus audio packets.

### Security, Privacy & License
- **Privacy Policy**: [PRIVACY.md](PRIVACY.md) · **Security**: [SECURITY.md](SECURITY.md)
- Undocumented Apple APIs for macOS Sidecar and virtual displays are isolated under `src/plat/private/`.
- Copyright 2026 MDZ. The macOS, Windows, and Linux host agents, virtual drivers, and `public/proto/af_direct_proto/` are licensed under [Apache License 2.0](LICENSE) (third-party notices in [NOTICE](NOTICE)). "Afar" name and icon are trademarks of MDZ (see Apache-2.0 Section 6).
