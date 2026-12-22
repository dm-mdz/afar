# Afar · 电脑副屏套件（macOS / Windows / Linux + iPad · v0.6.5）

<p align="center">
  <strong>让吃灰的 iPad 或闲置电脑，1 分钟变成你的 Mac + Windows + Linux 超低延迟触控副屏与无线麦克风</strong><br>
  <sub>完全免费 · 无订阅 · 无广告 · 不限同一 Apple 账号 · 零云端纯局域网/USB 直连 · Host Apache-2.0 + iPad GPL-3.0 全链路开源</sub>
</p>

<p align="center">
  <a href="https://apps.apple.com/app/id6834720178"><img src="https://img.shields.io/badge/App%20Store-Free%20(iPadOS%2027+)-111111?style=for-the-badge&logo=apple&logoColor=FFE45C" alt="App Store"></a>
  <a href="https://github.com/dm-mdz/afar/releases/latest"><img src="https://img.shields.io/github/v/release/dm-mdz/afar?style=for-the-badge&color=FFE45C&labelColor=111111" alt="Latest Release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/Host-Apache--2.0-111111?style=for-the-badge" alt="Host Apache-2.0"></a>
  <a href="ipad/LICENSE"><img src="https://img.shields.io/badge/iPad-GPL--3.0-111111?style=for-the-badge" alt="iPad GPL-3.0"></a>
</p>

<p align="center">
  <img src="assets/showcase.png" alt="Afar 0.6.5 Real iPad UI — Wireless 60fps HEVC touch display & 48kHz wireless mic for macOS, Windows, and Linux" width="800">
</p>

<p align="center">
  <a href="#中文">中文介绍</a> · <a href="#english">English</a> · <a href="https://apps.apple.com/app/id6834720178">免费下载 iPad App</a> · <a href="https://github.com/dm-mdz/afar/releases/latest">下载 Mac / Windows / Linux 安装包</a> · <a href="ipad/README.md">iPad 自编译指南</a>
</p>

---

## 中文

> **完全免费，零内购、零订阅、零云端追踪，宿主机、桌面控端与 iPad 客户端全链路开源。** 做 Afar 的初衷很简单——让手边的 iPad 和多台电脑真正互联起来，不再为副屏软件按年交订阅费。如果它帮到了你，欢迎点一个 **Star** 或在 App Store 留一句好评，这就是作者持续更新的最大动力。

### 3 步 1 分钟上手

1. **装电脑端**：在 [Releases](../../releases) 下载对应的 **macOS 安装包（Developer ID 签名 `Afar-0.6.5.dmg`）**、**Windows 安装包** 或 **Linux `.deb` 安装包（Ubuntu Wayland）** 并运行；
2. **装 iPad 端**：在 [App Store](https://apps.apple.com/app/id6834720178) 免费下载官方 **Afar**（也可按下方指南用 Xcode 从 `ipad/` 源码自编译，或直接用电脑自带的 **`afar-viewer`** 桌面控端互控）；
3. **点一下开用**：同一 Wi-Fi 或插一根 USB-C 线，在 iPad 或桌面控端输入一次性配对码，**1 秒连接变成触控副屏**。

<p align="center">
  <img src="assets/hero.jpg" alt="Steer your Mac, Windows, and Linux desktop wirelessly from bed with an iPad and voice input" width="760">
</p>

### 为什么选 Afar v0.6.5？（一表看懂差距）

| 能力 | **Afar v0.6.5（完全免费）** | Apple 原生随航（Sidecar） | 商业副屏软件（Duet / Luna 等） |
|---|---|---|---|
| 费用与订阅 | **完全免费、无广告、无内购** | 免费（仅限苹果生态） | 买断昂贵或按年付费订阅 |
| 支持电脑系统 | **macOS + Windows + Linux 三端宿主 + 桌面控端** | 仅 macOS | 部分跨平台（高阶功能多收费） |
| 账号与距离限制 | **不限 Apple 账号，局域网/USB-C 均可** | 必须同一 Apple 账户 + 10 米内 | 视产品而定，部分需注册云账号 |
| 不接显示器（无头主机） | **原生支持（Mac 虚拟屏 / Win 开源 `AfarVDD` / Linux Wayland 虚拟屏）** | 不稳定，常需买 HDMI 欺骗器 | 部分需购买专用硬件插头 |
| 双向声音 + 无线麦 | **支持（电脑声音下传 + 原声透传无线麦克风 + 防啸叫）** | 仅单向播放，不支持麦克风 | 多数不支持或高阶版收费 |
| 专业画板（原生随航） | **支持（Mac 端一键热切换原生随航）** | 原生支持 | 不支持 |
| 开源与隐私透明 | **全链路开源（Host Apache-2.0 + iPad GPL-3.0），零云端** | 闭源 | 闭源 |

### v0.6.5 重磅升级亮点

- **全平台原生桌面控端（`afar-viewer` · Windows / macOS / Linux 1:1 对齐 iPad）**：
  - 电脑之间也可免云端互相扩展/控制！支持默认 HEVC 4:4:4 与 D3D11 BT.709 色彩、单光标零重影、常驻托盘毫秒级热开窗、串流内毛玻璃屏幕排列以及双向 48kHz 加密音麦。
- **远程麦克风 V2（默认原声透传 + 可选无 AGC 降噪 + 外放自动防啸叫）**：
  - iPad 端默认切换为 RemoteIO **原声透传**（零 NS/AGC/AEC、去除多余滤波与软限幅），iPad 与桌面控端上行 Opus 统一升级为 **64kbps FULLBAND 纯 CELT（`DTX=0`）**，语音识别与通话自然度大幅跃升；
  - 音频弹层新增「**原声透传（默认）/ 语音降噪**」二段持久化切换（降噪挡同步关闭 AGC 消除底噪抽吸），外放与开麦同时开启时底层自动启用 VPIO 硬件 AEC 防啸叫，并彻底根治 iOS 27 音频路由自激断流。
- **Mac 画质对标原生随航 + 触控零卡键 + 统一 DM v3.5.1**：
  - Apple Silicon 高码率档（Wi-Fi 最高 36 Mbps、有线 40 Mbps）、Full Range sRGB、空载 CPU < 0.2%，双指缩放零卡键与 60Hz 丝滑单指惯性滚动；三端宿主与桌面控端共享 `DM v3.5.1` 纯 C11 底座与统一 CMake 工程。
- **一台 iPad / 桌面控端同时掌控 Mac + Windows + Linux（无头虚拟屏 + 10 指触控）**：
  - 覆盖 **macOS**、**Windows 10/11**（含开源用户态 `AfarVDD` 驱动）与 **Linux（Ubuntu Wayland + PipeWire + NVENC/VA-API）**，支持多机秒切、原生 10 指触控、图文剪贴板互传、Apple Pencil 压感悬停与 Mac 端一键热切原生随航。

### 适合哪些人立刻用起来？

- **Mac mini / Linux 工作站 / 无头主机玩家**：不用买副屏或 HDMI 欺骗器，iPad 点一下直接开干；
- **Mac + Windows + Linux 多机办公/开发者**：一台 iPad 兼顾公司 Windows、开发机 Linux 和家里 Mac，切机只需 1 秒；
- **移动办公 / 咖啡厅 / 床上刷电脑**：把旧 iPad 盘活成高分触控扩展屏，附带双向声音和语音输入；
- **注重隐私的极客**：纯 C11 轻量核心，0 云端中转、0 账号登录、0 遥测，宿主机与 iPad 端源码均可自行审计与编译。

### 仓库内容、双许可架构与设备要求

本仓库采用清晰的双许可隔离结构：
- **宿主机、虚拟驱动与独立协议库**（`src/`、`shell/`、`driver/`、`packaging/`、`public/proto/af_direct_proto/` 等）：采用 **[Apache License 2.0](LICENSE)**；
- **iPad 客户端**（`ipad/`）：采用 **[GNU GPL v3.0](ipad/LICENSE)**（详见 [ipad/README.md](ipad/README.md)）。欢迎审计、修改、提交 PR 与个人账号自编译自用；未经版权方（MDZ）书面许可，**严禁闭源或换皮套壳上架 App Store**。官方免费 [App Store 版](https://apps.apple.com/app/id6834720178) 由版权方（MDZ）独立分发；「Afar」名称与官方图标属 MDZ 商标，开源树中的 iPad 图标已替换为极简占位图标。

| 设备 | 最低要求 |
|---|---|
| macOS 宿主机 | Apple 芯片，macOS 27 及以上 |
| Windows 宿主机 | Windows 10 / 11（64 位 x64），建议具备 HEVC 硬件编码 GPU |
| Linux 宿主机 | Ubuntu 24.04 LTS 及以上（Wayland 桌面 + PipeWire），建议具备 NVIDIA NVENC 或 Intel/AMD VA-API HEVC 硬件编码 GPU |
| iPad 客户端 | iPadOS 27 及以上（[App Store 免费下载](https://apps.apple.com/app/id6834720178) 或从 `ipad/` 自编译） |
| 连接方式 | 同一局域网 Wi-Fi 或 USB-C 有线直连（仅 macOS「画板」原生随航额外需要同一 Apple 账户与蓝牙/接力） |

### 权限与安全设计（按需最小授权、零云端）

- **零云端、零落盘录像/录音**：画面、音频与输入全部在你的局域网或 USB-C 直连完成，绝不经过第三方服务器。
- **5 把独立密钥全链路 AEAD 加密**：配对默认关闭，开启后 10 分钟内通过 **EC-JPAKE** + 证书 SHA-256 指纹完成绑定（错 5 次指数退避锁定）；每次会话现算主密钥并派生视频、输入、控制、音频下行、音频上行 5 把 HKDF-SHA256 子密钥，全程 **ChaCha20-Poly1305 AEAD** + 防重放窗加密；macOS 自动检测 Apple SecureInput 密码框状态，三端断线立即 `RELEASE_ALL`。
- **最小权限原则**：macOS 仅用画板模式无需屏幕录制与辅助功能权限；Linux 通过 Wayland `xdg-desktop-portal` 显式授权录屏与 `libei` 输入会话；日常模式、Windows 与 Linux 端均不需要蓝牙。完整说明见 [SECURITY.md](SECURITY.md) 与 [PRIVACY.md](PRIVACY.md)。

### 开发者：从源码编译（纯 C11，无 Rust 依赖）

全部第三方 C 依赖（`DM v3.5.1` 及其内嵌单份 `libuv 1.52.2`、`mbedTLS 3.6.8`、`llhttp 9.4.4`、`yyjson 0.13.0`、`monocypher 4.x`，`opus / libopus 1.5.2`，以及 `ipad/third/libssh2` 1.11.1）均已内嵌，支持离线构建。

#### 1. macOS 宿主端
需要 Xcode 命令行工具、`cmake`（3.20+）与 `python3`：

```bash
python3 build.py check          # L0 静态门禁检查
python3 build.py build release  # 编译 Release 二进制（含 libuv / mbedTLS / opus）
./script/make-app.sh            # 生成 build/dist/Afar.app 和 Afar-0.6.5.dmg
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
  libsecret-1-dev libwayland-dev \
  libva-dev libdrm-dev libegl-dev

python3 build.py check                    # L0 静态门禁检查
python3 build.py build release            # 编译 build/linux-release/bin/afar-agent 与 afar-viewer
./packaging/linux/build_deb.sh            # 打包 dist/afar-agent_0.6.5_amd64.deb
sudo apt install ./dist/afar-agent_0.6.5_amd64.deb
systemctl --user enable --now afar-agent.service
```

- 硬件编码自动探测 NVIDIA NVENC（动态加载运行时驱动）与 Intel/AMD VA-API，并经 PipeWire 捕获画面与系统音/虚拟麦。
- 配置与日志：`~/.local/share/Afar/config.json`（或 `$XDG_DATA_HOME/Afar`，默认端口 `47911`，支持 `AFAR_DATA_DIR` 覆盖）与 `agent.log`。

#### 4. iPad 客户端（`ipad/`，GNU GPL v3.0）
需要 Mac + Xcode + `cmake`（3.20+），完整说明与许可细则见 [ipad/README.md](ipad/README.md)：

```bash
./script/build-ipad-deps.sh --sdk iphoneos   # 离线编译 mbedTLS / libssh2 / Opus 静态库
```

然后打开 `ipad/Afar.xcodeproj`，在 **Signing & Capabilities** 修改你自己的 Apple Team 与 Bundle Identifier（或复制 `ipad/Local.xcconfig.example` 为 `ipad/Local.xcconfig` 传入 `xcodebuild -xcconfig`）。无签名编译校验命令：

```bash
xcodebuild -project ipad/Afar.xcodeproj -scheme Afar \
  -configuration Release -sdk iphoneos \
  CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO \
  CODE_SIGN_IDENTITY="" DEVELOPMENT_TEAM="" build
```

#### 5. Windows 虚拟显示器驱动 `AfarVDD`（可选）
`driver/win/AfarVDD/` 提供纯用户态 UMDF2 + IddCx 虚拟屏驱动，需 Windows 10/11 WDK（默认查找 `C:\Program Files (x86)\Windows Kits\10`，可通过 `-WdkRoot` 或 `AFAR_WDK_ROOT` 指定）：

```powershell
.\driver\win\AfarVDD\build_vdd.ps1
```

产物输出在 `build\vdd-pkg\`；本地测试机可按需运行 `.\driver\win\sign_dev_drivers.ps1` 做本机免费测试签名（默认不动 `bcdedit`）。

#### 6. Apache-2.0 独立协议库（`public/proto/af_direct_proto/`）
纯 C11、零外部依赖，完整定义 24B 视频帧头、HEVC `CONFIG`/HVCC、UDP 视频分片与 XOR FEC、32B 输入头与离散键鼠/触控/Pencil TLV，以及双向 Opus 音频帧，第三方客户端可按 Apache-2.0 直接复用。

### 关于 macOS 私有接口与双许可证
- macOS 端随航、虚拟屏与部分显示模式使用了 Apple 未公开接口，集中隔离在 `src/plat/private/`，因此 Mac 端通过 Developer ID 签名 dmg 分发。
- Copyright 2026 MDZ。macOS、Windows 与 Linux 宿主程序、虚拟驱动与 `public/proto/af_direct_proto/` 采用 [Apache License 2.0](LICENSE)；`ipad/` 客户端采用 [GNU GPL v3.0](ipad/LICENSE)（第三方归属见 [NOTICE](NOTICE)）。「Afar」名称与官方图标为 MDZ 商标（依据 Apache-2.0 第 6 条及 GPL-3.0 第 7(e) 条不在开源授权范围内），修改后再发布请更换名称与图标。

---

## English

> **100% Free. No subscriptions, no in-app purchases, no ads, no cloud accounts — fully open source end-to-end.** Afar uses a clean dual-license boundary: the macOS, Windows & Linux host agents, virtual drivers, and wire protocol library are licensed under [Apache-2.0](LICENSE), while the iPad client (`ipad/`) is licensed under [GNU GPL v3.0](ipad/LICENSE). The official free [App Store release](https://apps.apple.com/app/id6834720178) is independently distributed by MDZ as the copyright holder. If Afar saves you a subscription or revives an idle iPad, a GitHub **Star** or App Store review makes our day.

### Up and Running in 1 Minute

1. **Install the Host**: Grab the Developer ID signed macOS build (`Afar-0.6.5.dmg`), Windows installer, or Linux `.deb` package (Ubuntu Wayland) from [Releases](../../releases).
2. **Install the iPad App**: Download the official **Afar** app free on the [App Store](https://apps.apple.com/app/id6834720178) (or build from `ipad/` yourself using Xcode; desktop-to-desktop control also works out of the box via `afar-viewer`).
3. **Pair & Go**: Connect over the same Wi-Fi or a USB-C cable, enter the one-time pairing code, and tap to start.

### Why Afar v0.6.5?

| Feature | **Afar v0.6.5 (Free)** | Apple Sidecar | Paid Apps (Duet / Luna) |
|---|---|---|---|
| Price | **100% Free, no subscriptions** | Free (Apple-only) | Paid / Yearly subscription |
| Host & Controller OS | **macOS + Windows + Linux (Hosts + Native Desktop Controller)** | macOS only | Varies (often paywalled) |
| Account / Range | **Any Apple ID, LAN or USB-C** | Same Apple ID, ~10m | Often requires cloud login |
| Headless Support | **Built-in (Mac virtual display / open-source Win `AfarVDD` / Linux Wayland virtual display)** | Unreliable without dummy plug | Often needs hardware dongle |
| 2-Way Audio + Mic | **Yes (Host audio + Raw-Passthrough wireless mic + speaker AEC)** | Audio out only | Rare / paid tier |
| Native Sidecar Mode | **One-tap switch on macOS** | Native | No |
| Open Source & Privacy | **End-to-end open source (Host Apache-2.0 + iPad GPL-3.0), zero cloud** | Closed | Closed |

### What's New & Highlights in v0.6.5

- **Native Cross-Platform Desktop Controller (`afar-viewer` for Windows, macOS & Linux)**: Full 1:1 parity with the iPad client—control any paired Mac, Windows, or Linux host from another computer with single-cursor tracking, HEVC 4:4:4 + D3D11 BT.709 color, instant warm-resident tray launch, frosted-glass monitor arrangement, and bidirectional encrypted audio.
- **Remote Mic V2 (Default Raw Passthrough, Optional AGC-Free Denoise & Speaker AEC)**: iPad microphone capture now defaults to RemoteIO raw passthrough (zero NS/AGC/AEC, no artificial HPF/soft-clipping), while both iPad and desktop controllers upgrade Opus uplink to pure CELT 64kbps FULLBAND (`DTX=0`). Includes a persisted 2-mode toggle ("Raw Passthrough" / "Voice Denoise" with `EnableAGC=0`), automatic VPIO hardware AEC anti-howling when iPad speaker playback is active, and a permanent fix for iOS 27 self-induced `RouteConfigurationChange` rebuild loops.
- **Sidecar-Grade macOS Visuals, Zero-Stuck-Key Touch & Unified DM v3.5.1**: Apple silicon bitrate tiers (up to 36 Mbps Wi-Fi / 40 Mbps wired), Full Range sRGB, `< 0.2%` idle CPU, zero-stuck-key pinch-zoom and smooth 60Hz inertial scrolling, all backed by the unified pure-C11 `DM v3.5.1` runtime and CMake build.
- **One Client for macOS, Windows & Linux + Headless Virtual Displays**: Native host agents with built-in macOS HiDPI virtual display, open-source Windows UMDF2/IddCx **`AfarVDD`**, and Linux Wayland (`xdg-desktop-portal` + PipeWire) virtual displays, native 10-finger touch, clipboard sync, Apple Pencil hover/pressure, one-tap macOS Sidecar ("Pro Draw"), and ChaCha20-Poly1305 AEAD encryption with 5 per-session HKDF-SHA256 keys.

### Requirements & Build from Source

All C dependencies (`DM v3.5.1` with deduplicated `libuv 1.52.2`, `mbedTLS 3.6.8`, `llhttp 9.4.4`, `yyjson 0.13.0`, `monocypher 4.x`, `opus 1.5.2`, `af_direct_proto`, and `ipad/third/libssh2` 1.11.1) are vendored in-tree (no Rust toolchain needed).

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
    libsecret-1-dev libwayland-dev \
    libva-dev libdrm-dev libegl-dev

  python3 build.py check
  python3 build.py build release
  ./packaging/linux/build_deb.sh
  sudo apt install ./dist/afar-agent_0.6.5_amd64.deb
  systemctl --user enable --now afar-agent.service
  ```
- **iPad Client (`ipad/`, GNU GPL v3.0)** (Mac + Xcode + `cmake` 3.20+; see [ipad/README.md](ipad/README.md) for full details):
  ```bash
  ./script/build-ipad-deps.sh --sdk iphoneos
  # Then open ipad/Afar.xcodeproj and set your Team & Bundle ID under Signing & Capabilities
  # (or copy ipad/Local.xcconfig.example -> ipad/Local.xcconfig for CLI -xcconfig).
  # Unsigned verification build:
  xcodebuild -project ipad/Afar.xcodeproj -scheme Afar \
    -configuration Release -sdk iphoneos \
    CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO \
    CODE_SIGN_IDENTITY="" DEVELOPMENT_TEAM="" build
  ```
- **Windows Virtual Display Driver (`AfarVDD`, optional, WDK required)**:
  ```powershell
  .\driver\win\AfarVDD\build_vdd.ps1
  ```
- **Standalone Apache-2.0 Wire Protocol (`public/proto/af_direct_proto/`)**: Zero-dependency pure C11 library covering video headers/FEC, input TLVs, and bidirectional Opus audio packets.

### Security, Privacy & Dual License
- **Privacy Policy**: [PRIVACY.md](PRIVACY.md) · **Security**: [SECURITY.md](SECURITY.md)
- Undocumented Apple APIs for macOS Sidecar and virtual displays are isolated under `src/plat/private/`.
- Copyright 2026 MDZ. The macOS, Windows, and Linux host agents, virtual drivers, and `public/proto/af_direct_proto/` are licensed under [Apache License 2.0](LICENSE). The iPad client (`ipad/`) is licensed under [GNU GPL v3.0](ipad/LICENSE) — auditing, PRs, and personal self-builds are welcome, while unauthorized closed-source redistribution or App Store repackaging is prohibited (the official free [App Store](https://apps.apple.com/app/id6834720178) release is independently distributed by MDZ). Third-party attributions are listed in [NOTICE](NOTICE). The "Afar" name and official App Store icon are trademarks of MDZ (Apache-2.0 Section 6 & GPL-3.0 Section 7(e)); the open-source tree ships with minimal placeholder icons.
