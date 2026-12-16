# Afar iPad Client (`ipad/`)

> **双许可边界声明 / Dual-License Notice**
> - 本目录（`ipad/`）下的第一方源码与工程文件采用 **GNU General Public License v3.0** 开源，完整条款见同目录 [LICENSE](LICENSE)。
> - 仓库其余部分（macOS / Windows / Linux 宿主机程序、虚拟驱动与 `public/proto/af_direct_proto/` 协议库）采用根目录 [Apache License 2.0](../LICENSE)；第三方组件归属见根目录 [NOTICE](../NOTICE)。

---

## 中文说明

### 1. 许可证、App Store 与商标条款

- **允许的开源使用**：欢迎按照 [GNU GPL v3.0](LICENSE) 审计源码、修改、提交 Pull Request，以及使用你自己的 Apple 账号自编译安装到自有 iPad 上使用。
- **禁止闭源与换皮上架 App Store**：未经版权方（MDZ）书面许可，**严禁**将本目录代码闭源分发或换皮套壳上架 App Store（GPLv3 明确禁止附加与许可证冲突的 DRM 分发限制）。
- **官方免费 App Store 版本**：[App Store 上的免费官方版 Afar](https://apps.apple.com/app/id6834720178) 由版权方（MDZ）以版权所有人身份独立签发与分发。
- **商标与图标保留**：「Afar」名称与官方 App Store 图标为 MDZ 商标，依据 GNU GPL v3.0 第 7(e) 条不在本开源许可授权范围内。开源仓库中的 `ipad/ios/Assets.xcassets/AppIcon.appiconset/` 仅包含极简占位图标；任何再发布请务必使用你自己的应用名称、图标与 Bundle Identifier。

### 2. 环境要求

- Apple Silicon Mac，已安装 Xcode（含 iOS / iPadOS SDK）
- `cmake`（3.20+）
- 目标系统：iPadOS 27.0+

### 3. 从源码编译步骤

所有第三方 C 依赖均已内嵌在仓库内（`mbedTLS 3.6.8`、`libssh2 1.11.1`、`Opus 1.5.2`），支持完全离线编译：

1. **构建 3 个 iOS 静态依赖库**（输出到 `build/third_smoke/<sdk>/`）：

   ```bash
   ./script/build-ipad-deps.sh --sdk iphoneos         # 真机（arm64）
   # 或 ./script/build-ipad-deps.sh --sdk iphonesimulator  # 模拟器
   ```

2. **配置你自己的签名与 Bundle ID**（二选一）：
   - **方式 A（Xcode 图形界面）**：打开 `ipad/Afar.xcodeproj`，选择 `Afar` scheme，在 **Target "Afar" -> Signing & Capabilities** 中选择你自己的 Apple Team 并修改唯一的 Bundle Identifier。
   - **方式 B（命令行 xcconfig）**：复制 `ipad/Local.xcconfig.example` 为 `ipad/Local.xcconfig`（已在 `.gitignore` 中忽略，不会被误提交），填入你的 `DEVELOPMENT_TEAM` 和 `PRODUCT_BUNDLE_IDENTIFIER`，编译时传入 `-xcconfig ipad/Local.xcconfig`。

3. **命令行无签名编译校验**（无需 Apple 开发者证书即可验证完整编译链接）：

   ```bash
   xcodebuild -project ipad/Afar.xcodeproj -scheme Afar \
     -configuration Release -sdk iphoneos \
     CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO \
     CODE_SIGN_IDENTITY="" DEVELOPMENT_TEAM="" build
   ```

---

## English

### 1. License, App Store & Trademark Policy

- **Permitted Open-Source Use**: Under the [GNU GPL v3.0](LICENSE), you are welcome to audit, modify, submit pull requests, and self-build this iPad client onto your own iPad using your personal Apple account.
- **No Closed-Source Forks or App Store Repackaging**: Without prior written permission from the copyright holder (MDZ), redistributing this code in closed-source form or repackaging/re-skinning it for the Apple App Store is prohibited (GPLv3 prohibits imposing incompatible DRM restrictions).
- **Official Free App Store Release**: The [official free Afar app on the App Store](https://apps.apple.com/app/id6834720178) is independently signed and distributed by MDZ as the copyright holder.
- **Trademarks & App Icons**: The name "Afar" and the official App Store app icon are trademarks of MDZ and are excluded from the license grant pursuant to GNU GPL v3.0 Section 7(e). The open-source tree ships with minimal placeholder icons under `ipad/ios/Assets.xcassets/AppIcon.appiconset/`. Any redistribution must use your own app name, icons, and Bundle Identifier.

### 2. Requirements

- Mac with Xcode (iOS / iPadOS SDK)
- `cmake` (3.20+)
- Deployment target: iPadOS 27.0+

### 3. Build from Source

All third-party C libraries (`mbedTLS 3.6.8`, `libssh2 1.11.1`, `Opus 1.5.2`) are vendored in this repository for reproducible offline builds:

1. **Build the three static iOS libraries** (outputs to `build/third_smoke/<sdk>/`):

   ```bash
   ./script/build-ipad-deps.sh --sdk iphoneos         # Device (arm64)
   # Or: ./script/build-ipad-deps.sh --sdk iphonesimulator  # Simulator
   ```

2. **Configure your own signing & Bundle Identifier** (choose one):
   - **Xcode GUI**: Open `ipad/Afar.xcodeproj`, select the `Afar` scheme, and set your Team and a unique Bundle Identifier under **Target "Afar" -> Signing & Capabilities**.
   - **CLI xcconfig**: Copy `ipad/Local.xcconfig.example` to `ipad/Local.xcconfig` (git-ignored), fill in your `DEVELOPMENT_TEAM` and `PRODUCT_BUNDLE_IDENTIFIER`, and pass `-xcconfig ipad/Local.xcconfig` to `xcodebuild`.

3. **Unsigned Release verification build**:

   ```bash
   xcodebuild -project ipad/Afar.xcodeproj -scheme Afar \
     -configuration Release -sdk iphoneos \
     CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO \
     CODE_SIGN_IDENTITY="" DEVELOPMENT_TEAM="" build
   ```
