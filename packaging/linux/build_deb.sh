#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

AF_DEB_VER_FALLBACK="0.6.3"
AF_VER=""
if [ -f "${ROOT_DIR}/src/af_modules.h" ]; then
  AF_VER="$(sed -n 's/^#define[[:space:]]\+AF_VERSION[[:space:]]\+"\([0-9]\+\.[0-9]\+\.[0-9]\+\)".*/\1/p' "${ROOT_DIR}/src/af_modules.h" | head -n 1)"
fi
if [ -z "${AF_VER}" ]; then
  AF_VER="${AF_DEB_VER_FALLBACK}"
fi

BIN_PATH="${1:-${ROOT_DIR}/build/linux-release/afar-agent}"
OUT_DIR="${2:-${ROOT_DIR}/dist}"
ARCH="${AF_DEB_ARCH:-amd64}"

for req in \
  "${BIN_PATH}" \
  "${ROOT_DIR}/shell/ui/arrange.html" \
  "${ROOT_DIR}/shell/ui/linux_setup.html" \
  "${SCRIPT_DIR}/afar-agent.service" \
  "${SCRIPT_DIR}/com.afar.agent.desktop" \
  "${SCRIPT_DIR}/com.afar.agent.svg"; do
  if [ ! -f "${req}" ]; then
    echo "ERROR: missing required file: ${req}" >&2
    exit 1
  fi
done

STAGE_DIR="$(mktemp -d)"
trap 'rm -rf "${STAGE_DIR}"' EXIT
chmod 0755 "${STAGE_DIR}"

install -d -m 0755 \
  "${STAGE_DIR}/DEBIAN" \
  "${STAGE_DIR}/usr" \
  "${STAGE_DIR}/usr/bin" \
  "${STAGE_DIR}/usr/share" \
  "${STAGE_DIR}/usr/share/afar-agent" \
  "${STAGE_DIR}/usr/share/afar-agent/ui" \
  "${STAGE_DIR}/usr/lib" \
  "${STAGE_DIR}/usr/lib/systemd" \
  "${STAGE_DIR}/usr/lib/systemd/user" \
  "${STAGE_DIR}/usr/share/applications" \
  "${STAGE_DIR}/usr/share/icons" \
  "${STAGE_DIR}/usr/share/icons/hicolor" \
  "${STAGE_DIR}/usr/share/icons/hicolor/scalable" \
  "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps"

install -m 0755 "${BIN_PATH}" "${STAGE_DIR}/usr/bin/afar-agent"
install -m 0644 "${ROOT_DIR}/shell/ui/arrange.html" "${STAGE_DIR}/usr/share/afar-agent/ui/arrange.html"
install -m 0644 "${ROOT_DIR}/shell/ui/linux_setup.html" "${STAGE_DIR}/usr/share/afar-agent/ui/linux_setup.html"
install -m 0644 "${SCRIPT_DIR}/afar-agent.service" "${STAGE_DIR}/usr/lib/systemd/user/afar-agent.service"
install -m 0644 "${SCRIPT_DIR}/com.afar.agent.desktop" "${STAGE_DIR}/usr/share/applications/com.afar.agent.desktop"
install -m 0644 "${SCRIPT_DIR}/com.afar.agent.svg" "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps/com.afar.agent.svg"

INSTALLED_KB="$(du -sk "${STAGE_DIR}/usr" | awk '{print $1}')"

cat > "${STAGE_DIR}/DEBIAN/control" <<EOF
Package: afar-agent
Version: ${AF_VER}
Section: net
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_KB}
Maintainer: Afar Maintainers <maintainers@afar.local>
Depends: libc6, libglib2.0-0t64 | libglib2.0-0, libgtk-4-1, libwebkitgtk-6.0-4, libpipewire-0.3-0t64 | libpipewire-0.3-0, libavahi-client3, libei1, libxkbcommon0, libva2, libva-drm2, libdrm2, libegl1
Recommends: intel-media-va-driver, mesa-va-drivers, wl-clipboard
Description: Afar wireless secondary display and audio host agent for Linux
 Native Wayland / PipeWire / NVENC / VA-API host agent that extends your Linux
 desktop to iPad with low-latency HEVC streaming, 10-point touch, bidirectional
 Opus audio, and a native PipeWire virtual microphone.
EOF

cat > "${STAGE_DIR}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
if command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database -q /usr/share/applications || true
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postinst"

cat > "${STAGE_DIR}/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
  if [ -n "${SUDO_USER:-}" ] && command -v systemctl >/dev/null 2>&1; then
    USER_UID="$(id -u "${SUDO_USER}" 2>/dev/null || true)"
    if [ -n "${USER_UID}" ] && [ -d "/run/user/${USER_UID}" ]; then
      su - "${SUDO_USER}" -c "XDG_RUNTIME_DIR=/run/user/${USER_UID} systemctl --user stop afar-agent.service" >/dev/null 2>&1 || true
    fi
  fi
fi
exit 0
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/prerm"

mkdir -p "${OUT_DIR}"
DEB_PATH="${OUT_DIR}/afar-agent_${AF_VER}_${ARCH}.deb"
if dpkg-deb --help 2>&1 | grep -q -- '--root-owner-group'; then
  dpkg-deb --build --root-owner-group "${STAGE_DIR}" "${DEB_PATH}"
else
  dpkg-deb --build "${STAGE_DIR}" "${DEB_PATH}"
fi
echo "Built ${DEB_PATH}"
