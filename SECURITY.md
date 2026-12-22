# 安全架构与漏洞报告 / Security Architecture & Vulnerability Reporting

最后更新：2026 年 12 月 21 日（v0.6.5） · Last updated: December 21, 2026 (v0.6.5)

## 报告安全问题 / Reporting Security Issues

**中文**：发现安全漏洞请不要开公开 Issue。请在本仓库的 **Security › Report a vulnerability**（GitHub 私密漏洞报告）里提交，写清受影响的版本、复现步骤和可能的影响。我们会尽快回复，修复发布前不会公开细节。

**English**: Please do not open a public issue for security vulnerabilities. Use **Security › Report a vulnerability** (GitHub private vulnerability reporting) in this repository and include the affected version, steps to reproduce, and the potential impact. We will reply as soon as we can and will not disclose details before a fix is released.

**支持的版本 / Supported versions**：只有最新发布的版本会收到安全修复。Only the latest release receives security fixes.

---

## v0.6.5 安全与加密模型（中文）

Afar 仅在本地局域网或 USB-C 直连内工作，零云端中转、零落盘录像与录音。v0.6.5 覆盖 **macOS、Windows 与 Linux 三端宿主机及原生桌面控端（`afar-viewer`）与 iPad 客户端**，将 HTTPS 控制面、UDP 视频流、UDP 输入控制面与 UDP 双向音频通道按信道、方向与密钥严格隔离：

1. **HTTPS 控制面（独立线程 + 证书钉扎 + 内存擦零）**
   - 宿主端（macOS / Windows / Linux）由独立 `T_https` 线程运行内嵌 mbedTLS TLS 1.3（向下兼容已配对旧客户端的 TLS 1.2），仅使用本机生成的自签叶证书，通过局域网 Bonjour / mDNS `_afar._tcp`（或 USB-C 直连）发现。
   - **平时默认关闭配对**：仅在用户主动打开配对窗口或运行 `pair-code` 后的 10 分钟内开启；配对基于 **EC-JPAKE** 协商会话密钥并核验双端证书 SHA-256 指纹（配对码不在线路明文传输），单码最多允许 5 次失败并触发指数退避锁定（最长 1 小时）。
   - 配对完成后 iPad 钉扎宿主机叶证书 SHA-256 指纹，宿主端仅存令牌哈希；可选的 macOS 登录密码先经系统校验再存入 macOS 钥匙串；Linux 端可选本地 PAM 解锁仅在用户主动输入密码时在内存中即时校验，校验后立即安全擦零且**绝不落盘存储密码**。
   - 含密钥、令牌或凭据的敏感 HTTP、JSON 与会话密钥缓冲区在释放前统一执行安全擦零（`dm_secure_zero`）。

2. **日常模式密钥派生（单次会话隔离 · 5 把域隔离密钥）**
   - 每次通过已认证的 `POST /direct/start` 建立直连会话时，生成全新随机 32B 会话主密钥与 8B 大端 `session_id`（严禁任何重连复用 `(master_key, session_id)`）。
   - 使用 **HKDF-SHA256**（以 `sid_be8[8]` 为盐）派生 **5 把互不交叉的 32B 域隔离子密钥**：
     - `k_vid_auth`：UDP 视频流与视频控制加密；
     - `k_in_i2m`：iPad → Host 输入加密；
     - `k_ctl_m2i`：Host → iPad 控制回执加密；
     - `k_aud_m2i`：Host → iPad 系统声音下行加密；
     - `k_aud_i2m`：iPad → Host 麦克风上行加密。

3. **UDP 视频流通道（ChaCha20-Poly1305 AEAD + 交错 XOR FEC + 单客锁定）**
   - 所有视频分片与控制包均采用 **ChaCha20-Poly1305 AEAD** 认证加密（密钥 `k_vid_auth`，16B 外层头 `[u8 sid_be8[8]][u64_le pkt_seq]` 作为 AAD，12B 方向隔离 Nonce `dir=3` i2m / `dir=4` m2i），并配 **64-bit 滑动防重放窗口**。
   - 会话建立后，iPad 发送加密 `HELLO` 包完成握手，宿主端在 AEAD 验签与滑窗检查双双通过后**立即锁定单一对端地址（`peer_addr`）**并拒收任何其他来源；超时无 `KEEPALIVE`、收到 `BYE` 或设备被取消配对时立即断流。
   - 视频帧采用交错 XOR FEC 抗丢包分片并通过加密回传的丢包率反馈自适应码率，零云端中转、零落盘录像。

4. **UDP 控制与输入通道（ChaCha20-Poly1305 AEAD + 滑动防重放窗）**
   - 所有 UDP 报文均采用 **ChaCha20-Poly1305 AEAD** 认证加密（16B Poly1305 Tag）。
   - **16B 外层头作为 AAD**：`[u8 sid_be8[8]][u64_le pkt_seq]`，绑定会话标识与包序号，防篡改与跨会话混包。
   - **12B 方向隔离 Nonce**：`[u32_le dir (1=i2m, 2=m2i)][u64_le pkt_seq]`，双向密钥与 Nonce 完全隔离；`pkt_seq` 从 `1` 起单调递增（拒收 `0`，并在上限 `UINT64_MAX - 1024` 前停止复用）。
   - **64-bit 滑动防重放窗口**：拒绝任何重复或落后于窗口的旧包；仅在 AEAD 验签与滑窗检查双双通过后，才更新对端地址（`peer_addr`），防止未认证伪造源地址劫持。

5. **UDP 双向音频与麦克风通道（ChaCha20-Poly1305 AEAD + 独立密钥 + 最小权限桥接）**
   - 宿主系统声音下行（`k_aud_m2i`）与 iPad 麦克风上行（`k_aud_i2m`）均采用 **ChaCha20-Poly1305 AEAD** 认证加密、16B 外层头 AAD、方向隔离 Nonce（`dir=5` 宿主→iPad，`dir=6` iPad→宿主）与 **64-bit 滑动防重放窗口**，并实施加密 `HELLO` / `SET_STATE` / `KEEPALIVE` / `BYE` 握手与单一对端地址锁定。
   - **默认关闭、按需激活**：下行系统音与上行麦克风均受显式会话状态位（`SET_STATE`）门控，采用内嵌 `libopus 1.5.2` 编码（v0.6.5 上行麦克风默认采用纯 CELT 64kbps FULLBAND 原声透传、`DTX=0`，支持可选无 AGC 语音降噪与外放硬件 AEC 防啸叫）；会话结束、断线、吊销配对或对端超时后立即停采停播并安全擦零会话音频密钥（`dm_secure_zero`），全程零云端、零落盘录音。
   - **宿主侧最小权限虚拟麦克风隔离**：
     - **macOS**：`driver/mac/AfarMicDriver` 为纯用户态沙盒安全 CoreAudio `AudioServerPlugIn`（`AudioServerPlugIn_SandboxSafe=true`），零内核扩展（kext）、零跨进程 IPC 与共享内存；
     - **Windows**：`af_win_audio_up.c` 通过 WASAPI 严格白名单/黑名单设备匹配，仅允许写入已签名的虚拟声卡输入口，绝不误走物理扬声器或耳机；
     - **Linux**：基于原生用户态 **PipeWire** 捕获系统音并按需暴露虚拟麦克风节点，无需内核模块或 root 权限。

6. **宿主虚拟屏驱动与输入安全（macOS / Windows / Linux）**
   - **macOS SecureInput**：周期性检测 Apple SecureInput 状态（系统密码框、钥匙串授权框等）并通过加密控制通道实时通知 iPad 端展示轻量提示（macOS 原生阻断第三方进程监听按键，Afar 全程绝不记录、缓存或上传任何按键内容）。
   - **Windows 虚拟屏与输入隔离**：`driver/win/AfarVDD` 为纯用户态 UMDF2/IddCx 虚拟显示驱动（无内核态代码），控制管道使用最小权限 SDDL（仅 `SYSTEM`、`LOCAL SERVICE`、`Administrators` 完全控制，交互用户仅读写）；输入注入仅在活跃直连会话期间运行，按需安全桌面通道隔离管理且绝不记录或缓存按键内容。
   - **Linux Wayland Portal 授权与输入隔离**：通过 Wayland XDG Desktop Portal / Mutter `ScreenCast` 与 `RemoteDesktop`（`libei`）及 PipeWire 仅在用户显式桌面授权后捕获虚拟/物理画面与注入输入，可选本地 PAM 解锁仅在用户主动输入凭据时运行且绝不落盘存储密码，全程不记录或缓存按键内容。
   - **三端 `RELEASE_ALL` 保护**：当 iPad 退后台、主动断开、设备被吊销配对，或宿主看门狗连续 1.5 秒未收到合法加密 UDP 包（含心跳）时，立即执行 **`RELEASE_ALL`**，释放全部按键、修饰键、鼠标键、触控与 Apple Pencil 状态，杜绝卡键与残留输入。

---

## v0.6.5 Security & Encryption Model (English)

Afar operates strictly over your local network or USB-C direct link with zero cloud relays and zero on-disk audio/video recording. In v0.6.5, **macOS, Windows, and Linux host agents, native desktop controllers (`afar-viewer`), and the iPad client** cryptographically isolate the HTTPS control plane, UDP video stream, UDP input/control channel, and UDP bidirectional audio channel:

1. **HTTPS Control Plane (Dedicated Thread + Cert Pinning + Zero-on-Free)**
   - Host agents (macOS, Windows & Linux) run an isolated `T_https` thread powered by vendored mbedTLS TLS 1.3 (preserving TLS 1.2 compatibility for already-paired legacy clients) with a local self-signed leaf certificate discovered via Bonjour / mDNS `_afar._tcp` (or USB-C direct).
   - **Pairing closed by default**: opens for 10 minutes only when explicitly triggered from the UI or `pair-code`. Uses **EC-JPAKE** key agreement with mutual certificate SHA-256 fingerprint verification (the 6-digit code is never sent in cleartext), capped at 5 attempts per code with exponential backoff (up to 1 hour).
   - Paired clients pin the host leaf certificate's SHA-256 fingerprint; the host stores only token hashes, optional macOS login passwords are verified before being stored in macOS Keychain, and optional Linux local PAM unlock runs only when actively entered by the user, is wiped in memory (`dm_secure_zero`), and is **never stored on disk**.
   - Sensitive HTTP, JSON, and key buffers carrying tokens, keys, or credentials are explicitly wiped (`dm_secure_zero`) before being freed.

2. **Per-Session Key Derivation (5 Domain-Separated Subkeys)**
   - Each authenticated `POST /direct/start` generates a fresh random 32-byte session master key and 8-byte big-endian `session_id` (reusing `(master_key, session_id)` across reconnects is strictly forbidden).
   - **HKDF-SHA256** (salted with `sid_be8[8]`) derives **five domain-separated 32-byte subkeys**:
     - `k_vid_auth` (UDP video stream & video control)
     - `k_in_i2m` (iPad → Host input)
     - `k_ctl_m2i` (Host → iPad control/ACK)
     - `k_aud_m2i` (Host → iPad system audio downlink)
     - `k_aud_i2m` (iPad → Host microphone uplink)

3. **UDP Video Stream (ChaCha20-Poly1305 AEAD + Interleaved XOR FEC + Single-Peer Lock)**
   - Every video chunk and control datagram is authenticated and encrypted with **ChaCha20-Poly1305 AEAD** (`k_vid_auth`, 16-byte outer header `[u8 sid_be8[8]][u64_le pkt_seq]` as AAD, 12-byte direction-isolated Nonce `dir=3` i2m / `dir=4` m2i) and protected by a **64-bit sliding anti-replay window**.
   - After session setup, the iPad sends an encrypted `HELLO` datagram; once AEAD verification and replay checks pass, the host **locks to that single peer address (`peer_addr`)** and rejects packets from any other source. Missing `KEEPALIVE` past timeout, an encrypted `BYE`, or device revocation immediately tears down the stream.
   - Frames use interleaved XOR FEC for wireless packet-loss resilience and encrypted receiver loss feedback for adaptive bitrate—with zero cloud relay and zero on-disk recording.

4. **UDP Control & Input Channel (ChaCha20-Poly1305 AEAD + 64-bit Anti-Replay Window)**
   - Every UDP datagram is encrypted and authenticated with **ChaCha20-Poly1305 AEAD** (16-byte Poly1305 tag).
   - **16-byte outer header as AAD**: `[u8 sid_be8[8]][u64_le pkt_seq]`, binding both session identity and packet sequence number.
   - **12-byte direction-isolated Nonce**: `[u32_le dir (1=i2m, 2=m2i)][u64_le pkt_seq]`, with strictly monotonic `pkt_seq` starting at `1` (rejecting `0` and halting before `UINT64_MAX - 1024`).
   - **64-bit sliding anti-replay window**: drops duplicate and stale packets; the peer UDP endpoint address is updated only after both AEAD verification and replay-window checks succeed.

5. **UDP Bidirectional Audio & Microphone Channel (ChaCha20-Poly1305 AEAD + Least-Privilege Bridges)**
   - Host system audio downlink (`k_aud_m2i`) and iPad microphone uplink (`k_aud_i2m`) are encrypted and authenticated with **ChaCha20-Poly1305 AEAD**, 16-byte outer header AAD, direction-isolated Nonces (`dir=5` host→iPad, `dir=6` iPad→host), and a **64-bit sliding anti-replay window**, with encrypted `HELLO` / `SET_STATE` / `KEEPALIVE` / `BYE` signaling and single-peer address lock.
   - **Default-off & opt-in**: both audio directions are gated by explicit session state (`SET_STATE`), encoded with vendored `libopus 1.5.2` (in v0.6.5, microphone uplink defaults to pure CELT 64kbps FULLBAND raw passthrough with `DTX=0`, optional AGC-free voice denoise, and automatic speaker hardware AEC), and torn down immediately with key zeroing (`dm_secure_zero`) on session end, disconnect, revocation, or peer timeout—zero cloud relay and zero on-disk recording.
   - **Least-privilege virtual microphone isolation**:
     - **macOS**: `driver/mac/AfarMicDriver` is a pure user-mode, sandbox-safe CoreAudio `AudioServerPlugIn` (`AudioServerPlugIn_SandboxSafe=true`) with zero kernel extensions (kext), zero IPC, and zero shared memory.
     - **Windows**: `af_win_audio_up.c` enforces a strict WASAPI device allowlist/denylist so microphone audio only writes to signed virtual audio cable inputs and never routes to physical speakers or headphones.
     - **Linux**: captures system audio and exposes an on-demand virtual microphone node natively in user space via **PipeWire** with no kernel module or root privileges required.

6. **Host Driver & Input Safety (macOS, Windows & Linux)**
   - **macOS Apple SecureInput**: monitors macOS SecureInput state (password prompts, Keychain dialogs, etc.) and notifies the iPad over the encrypted control channel to display a lightweight indicator; keystrokes are never logged, cached, or transmitted elsewhere.
   - **Windows Virtual Display & Input Isolation**: `driver/win/AfarVDD` runs strictly in user mode (UMDF2/IddCx, no kernel-mode driver) with a least-privilege Named Pipe SDDL (`SYSTEM`, `LOCAL SERVICE`, and `Administrators` full access; `Interactive Users` read/write only). Input injection runs only during active direct sessions with isolated on-demand secure desktop handling and zero keystroke logging or caching.
   - **Linux Wayland Portal Consent & Input Isolation**: captures display/virtual screens and injects input solely via user-consented Wayland XDG Desktop Portal / Mutter `ScreenCast` & `RemoteDesktop` (`libei`) and PipeWire sessions; optional local PAM unlock runs only on explicit user credential entry with zero on-disk password storage and zero keystroke logging or caching.
   - **Cross-platform `RELEASE_ALL`**: app backgrounding, session disconnect, device revocation, or a 1.5-second UDP watchdog timeout triggers **`RELEASE_ALL`**, immediately releasing all held keys, modifiers, mouse buttons, touch, and Apple Pencil states.
