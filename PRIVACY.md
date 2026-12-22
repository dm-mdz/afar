# Afar 隐私政策 / Privacy Policy

最后更新：2026 年 12 月 21 日（v0.6.5） · Last updated: December 21, 2026 (v0.6.5)

## 中文

Afar（iPad App、Windows / macOS / Linux 桌面控端以及 macOS / Windows / Linux 宿主端）**不收集、不上传、不出售任何个人数据**，也没有任何追踪、广告或统计分析。

- **只在你的局域网或 USB 直连中工作（零云端中转）**：iPad App 只和你自己配对过的 Mac、Windows 或 Linux 宿主机在本地局域网或 USB-C 有线直连内点对点加密通信，不经过我们或任何第三方服务器。
- **保存在你设备上的信息**：已配对的宿主机列表（Mac / Windows / Linux）、配对令牌（宿主端仅存哈希）、你选择保存的 Mac 登录密码，只存在你设备的系统钥匙串与 App 本地存储里，用于连接和远程解锁；在 App 里删除设备或取消配对即可清除。Linux 端可选本地 PAM 解锁仅在你主动输入密码时在内存中即时校验，**绝不落盘存储密码**。
- **画面捕获与虚拟显示器（仅「日常」直连模式）**：
  - **macOS 屏幕录制权限（可选）**：在「日常」模式下，Mac 端使用 Apple ScreenCaptureKit 捕获内置 HiDPI 虚拟屏画面；如果只使用「画板」（Sidecar）模式，可完全不授予此权限。
  - **Windows 画面捕获与虚拟屏驱动**：Windows 端通过 DXGI Desktop Duplication / Windows.Graphics.Capture 捕获画面，并可按需配合本地开源用户态虚拟显示驱动 `AfarVDD`（UMDF2/IddCx）提供无头扩展屏。
  - **Linux 画面捕获与虚拟屏（Wayland）**：Linux 端通过 Wayland XDG Desktop Portal / Mutter ScreenCast 与 PipeWire 在用户显式授权后捕获画面及虚拟扩展屏。
  - 三端画面均经局域网或 USB 点对点端到端加密（ChaCha20-Poly1305 AEAD UDP 直传，控制面为 TLS 1.3）发送至你已配对的 iPad，**零云端中转、零本地落盘录像或截屏存储**。
- **输入注入与安全输入保护（仅「日常」直连模式）**：
  - **仅在直连会话活跃期间**将 iPad 端发来的键盘、鼠标、触控、Apple Pencil 及输入法文本事件注入宿主机（macOS 通过辅助功能权限，仅用「画板」模式可不授权；Windows 通过系统输入注入与按需安全桌面通道；Linux 通过 Wayland XDG Desktop Portal / Mutter RemoteDesktop 与 `libei` 授权会话）。
  - 会话结束、退后台或断线时立即停止注入并释放全部按键状态；macOS 进入安全密码输入态（Apple SecureInput）时在 iPad 端给出轻量提示，三端全程**绝不记录、缓存或上传任何按键内容**。
- **双向加密音频与虚拟麦克风通道（按需开启）**：
  - **宿主系统声音下行（Host → iPad）**：仅在直连会话活跃且用户主动开启音频下行时采集宿主系统音频（macOS CoreAudio / ScreenCaptureKit，Windows WASAPI 环回，Linux PipeWire），经本地 Opus 编码和 ChaCha20-Poly1305 AEAD 加密直传至 iPad，**零云端中转、零本地录音落盘**。
  - **iPad 麦克风上行（iPad → Host，默认关闭）**：仅在用户明确授权 iPad 麦克风权限并在活跃直连会话中手动开启麦克风上行时采集人声，经独立方向隔离密钥的 ChaCha20-Poly1305 AEAD 加密通道直传至已配对宿主机的本地虚拟麦克风桥接（macOS 经沙盒安全的纯用户态 CoreAudio 插件 `Afar Virtual Microphone`；Windows 经 WASAPI 严格限定仅写入已签名虚拟声卡输入口，绝不误走物理扬声器；Linux 经原生用户态 PipeWire 虚拟麦克风节点暴露，无需第三方内核驱动）。全程**零云端中转、零录音落盘、零语音转写或分析**。
- **蓝牙权限（仅 macOS「画板」模式可选）**：仅用于 macOS「画板」（Sidecar）模式下的经典蓝牙键盘自动交接；「日常」直连模式、Windows 与 Linux 宿主端完全不依赖蓝牙。
- **面容 ID / 触控 ID**：只用于在远程解锁前确认是你本人，由系统完成，App 拿不到你的生物特征信息。
- **本地网络与系统事件（Apple Events）权限**：本地网络用于通过 Bonjour / mDNS 在局域网发现并连接你的宿主机；macOS 系统事件仅用于辅助设置向导或你主动发起的远程重启。
- **不面向儿童收集信息**：我们不收集任何人的信息，包括儿童。

如果以后有任何变化，会在这里更新本政策。有问题请在 GitHub 提 issue：https://github.com/dm-mdz/afar/issues

## English

Afar (the iPad app, Windows / macOS / Linux desktop controllers, and the macOS / Windows / Linux host agents) **does not collect, upload, or sell any personal data**. There is no tracking, advertising, or analytics.

- **Local network or USB-C direct only (zero cloud relay)**: the iPad app communicates exclusively with Mac, Windows, or Linux hosts you have paired, over encrypted peer-to-peer LAN or USB-C connections. Nothing passes through our servers or any third party.
- **Stored on your device**: the list of paired hosts (Mac / Windows / Linux), pairing tokens (stored hashed on the host), and—if you choose to save it—your Mac login password are kept only in your device's Keychain and local app storage to connect to and remotely unlock your host. Removing or unpairing a device erases them. On Linux, optional local PAM unlock runs only when you actively enter your password, validates it in memory via local PAM, and **never persists passwords to disk**.
- **Screen capture & virtual display ("Daily" direct mode only)**:
  - **macOS Screen Recording permission (optional)**: in Daily mode, the Mac agent uses Apple ScreenCaptureKit to capture the built-in HiDPI virtual display. You do not need to grant this permission if you only use "Pro Draw" (Sidecar) mode.
  - **Windows screen capture & virtual display driver**: the Windows agent captures display frames via DXGI Desktop Duplication / Windows.Graphics.Capture and can optionally use the bundled open-source user-mode virtual display driver `AfarVDD` (UMDF2/IddCx) for headless extended displays.
  - **Linux screen capture & virtual display (Wayland)**: the Linux agent captures display frames and virtual extended screens via Wayland XDG Desktop Portal / Mutter ScreenCast and PipeWire after explicit user consent.
  - Across all three platforms, video streams directly over ChaCha20-Poly1305 AEAD UDP with a TLS 1.3 control plane to your paired iPad—**zero cloud relay and zero on-disk recording or screenshot storage**.
- **Input injection & secure input protection ("Daily" direct mode only)**:
  - Keyboard, mouse, touch, Apple Pencil, and IME text events from your iPad are injected into the host **solely while a direct session is active** (via macOS Accessibility permission—not required if you only use Pro Draw—Windows input injection with on-demand secure desktop support, or Linux Wayland XDG Desktop Portal / Mutter RemoteDesktop & `libei`).
  - Injection stops immediately and all held keys/buttons are released on disconnect, backgrounding, or watchdog timeout. When macOS enters a secure password field (Apple SecureInput), Afar displays a lightweight notice on iPad. Keystrokes are **never logged, cached, or uploaded** on any platform.
- **Bidirectional encrypted audio & virtual microphone channel (opt-in)**:
  - **Host system audio downlink (Host → iPad)**: captured only while a direct session is active and audio downlink is enabled (macOS CoreAudio / ScreenCaptureKit, Windows WASAPI loopback, Linux PipeWire), Opus-encoded locally, and streamed over ChaCha20-Poly1305 AEAD UDP—**zero cloud relay and zero on-disk audio recording**.
  - **iPad microphone uplink (iPad → Host, off by default)**: captured only when you grant iPad microphone permission and explicitly enable microphone uplink during an active direct session. Audio is Opus-encoded and transmitted over a direction-isolated ChaCha20-Poly1305 AEAD UDP channel directly to the paired host's local virtual microphone bridge (macOS sandbox-safe user-mode CoreAudio plugin `Afar Virtual Microphone`; Windows WASAPI bridge strictly constrained to signed virtual audio cable inputs and never physical speakers; Linux native user-space PipeWire virtual microphone node requiring no third-party kernel driver). **Zero cloud relay, zero on-disk recording, and zero speech transcription or analytics.**
- **Bluetooth permission (optional, macOS "Pro Draw" mode only)**: used solely for classic Bluetooth keyboard hand-over during macOS Sidecar ("Pro Draw") sessions. Daily direct mode, Windows, and Linux hosts do not use Bluetooth.
- **Face ID / Touch ID**: used only to confirm it is you before a remote unlock. The system performs the check; the app never receives biometric data.
- **Local Network & Apple Events permissions**: Local Network is used to discover and connect to your hosts via Bonjour / mDNS; macOS Apple Events is used only to assist with setup guidance or user-initiated remote restarts.
- **Children**: we collect no information from anyone, including children.

Any change will be posted here. Questions: https://github.com/dm-mdz/afar/issues
