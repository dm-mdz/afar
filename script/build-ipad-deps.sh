#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Offline cross-compiler for Afar iPad static C dependencies:
#   mbedTLS 3.6.8 + libssh2 1.11.1 + Opus 1.5.2
# Outputs to build/third_smoke/<sdk>/{mbedtls/library,libssh2/src,opus}/
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

SDK_MODE="iphoneos"
DEPLOY_TARGET="27.0"
JOBS=""

usage() {
  cat <<'EOF'
Usage: script/build-ipad-deps.sh [options]

Build vendored static C libraries (mbedTLS 3.6.8, libssh2 1.11.1, Opus 1.5.2)
for ipad/Afar.xcodeproj into build/third_smoke/<sdk>/.

Options:
  --sdk <iphoneos|iphonesimulator|all>  Target Apple SDK (default: iphoneos)
  --deploy-target <ver>                 iOS/iPadOS deployment target (default: 27.0)
  -j, --jobs <N>                        Parallel build jobs (default: ncpu)
  -h, --help                            Show this help message
EOF
}

say() {
  printf '[build-ipad-deps] %s\n' "$*"
}

die() {
  printf '[build-ipad-deps] ERROR: %s\n' "$*" >&2
  exit 1
}

require_arg() {
  if [[ $# -lt 2 || -z "${2}" ]]; then
    die "option '$1' requires a non-empty argument"
  fi
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --sdk)
      require_arg "$@"
      SDK_MODE="$2"
      shift 2
      ;;
    --deploy-target)
      require_arg "$@"
      DEPLOY_TARGET="$2"
      shift 2
      ;;
    -j|--jobs)
      require_arg "$@"
      JOBS="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      die "unknown argument: $1 (use --help for usage)"
      ;;
  esac
done

case "${SDK_MODE}" in
  iphoneos)
    SDKS=("iphoneos")
    ;;
  iphonesimulator)
    SDKS=("iphonesimulator")
    ;;
  all)
    SDKS=("iphoneos" "iphonesimulator")
    ;;
  *)
    die "invalid --sdk '${SDK_MODE}' (expected iphoneos, iphonesimulator, or all)"
    ;;
esac

if [[ -z "${JOBS}" ]]; then
  JOBS="$(sysctl -n hw.ncpu 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
fi

find_cmake() {
  if [[ -n "${CMAKE:-}" && -x "${CMAKE}" ]]; then
    printf '%s\n' "${CMAKE}"
    return 0
  fi
  if command -v cmake >/dev/null 2>&1; then
    command -v cmake
    return 0
  fi
  for cand in /opt/homebrew/bin/cmake /usr/local/bin/cmake; do
    if [[ -x "${cand}" ]]; then
      printf '%s\n' "${cand}"
      return 0
    fi
  done
  die "cmake not found in PATH (set CMAKE=/path/to/cmake or install CMake)"
}

CMAKE_BIN="$(find_cmake)"

MBEDTLS_SRC="${ROOT_DIR}/public/dm/core/mbedtls"
LIBSSH2_SRC="${ROOT_DIR}/ipad/third/libssh2"
OPUS_SRC="${ROOT_DIR}/public/third/opus"
DM_CORE_INC="${ROOT_DIR}/public/dm/core"

[[ -d "${MBEDTLS_SRC}" ]] || die "missing mbedTLS source directory: ${MBEDTLS_SRC}"
[[ -d "${LIBSSH2_SRC}" ]] || die "missing libssh2 source directory: ${LIBSSH2_SRC}"
[[ -d "${OPUS_SRC}" ]] || die "missing Opus source directory: ${OPUS_SRC}"
[[ -f "${DM_CORE_INC}/mbedtls_user_config.h" ]] || die "missing ${DM_CORE_INC}/mbedtls_user_config.h"

build_for_sdk() {
  local sdk="$1"
  local arch="arm64"
  if [[ "${sdk}" == "iphonesimulator" ]]; then
    arch="$(uname -m)"
  fi

  local sysroot
  sysroot="$(xcrun --sdk "${sdk}" --show-sdk-path 2>/dev/null || true)"
  [[ -n "${sysroot}" && -d "${sysroot}" ]] || die "Xcode SDK '${sdk}' not found via xcrun"

  local out="${ROOT_DIR}/build/third_smoke/${sdk}"
  mkdir -p "${out}"

  local mbedtls_cflags="-I${DM_CORE_INC} -DMBEDTLS_USER_CONFIG_FILE=\\\"mbedtls_user_config.h\\\""

  say "building mbedTLS 3.6.8 for ${sdk} (${arch}, target ${DEPLOY_TARGET})..."
  "${CMAKE_BIN}" -S "${MBEDTLS_SRC}" -B "${out}/mbedtls" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="${sdk}" \
    -DCMAKE_OSX_ARCHITECTURES="${arch}" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="${DEPLOY_TARGET}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_C_FLAGS="${mbedtls_cflags}" \
    -DENABLE_PROGRAMS=OFF \
    -DENABLE_TESTING=OFF \
    -DUSE_STATIC_MBEDTLS_LIBRARY=ON \
    -DUSE_SHARED_MBEDTLS_LIBRARY=OFF
  "${CMAKE_BIN}" --build "${out}/mbedtls" --target mbedtls mbedx509 mbedcrypto --parallel "${JOBS}"

  for lib in libmbedtls.a libmbedx509.a libmbedcrypto.a; do
    [[ -f "${out}/mbedtls/library/${lib}" ]] || die "missing mbedTLS artifact: ${out}/mbedtls/library/${lib}"
  done

  say "building libssh2 1.11.1 for ${sdk} (${arch}, target ${DEPLOY_TARGET})..."
  "${CMAKE_BIN}" -S "${LIBSSH2_SRC}" -B "${out}/libssh2" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="${sdk}" \
    -DCMAKE_OSX_ARCHITECTURES="${arch}" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="${DEPLOY_TARGET}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_C_FLAGS="${mbedtls_cflags}" \
    -DCRYPTO_BACKEND=mbedTLS \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_STATIC_LIBS=ON \
    -DBUILD_EXAMPLES=OFF \
    -DBUILD_TESTING=OFF \
    -DENABLE_ZLIB_COMPRESSION=OFF \
    -DMBEDTLS_INCLUDE_DIR="${MBEDTLS_SRC}/include" \
    -DMBEDCRYPTO_LIBRARY="${out}/mbedtls/library/libmbedcrypto.a"
  "${CMAKE_BIN}" --build "${out}/libssh2" --target libssh2_static --parallel "${JOBS}"

  [[ -f "${out}/libssh2/src/libssh2.a" ]] || die "missing libssh2 artifact: ${out}/libssh2/src/libssh2.a"

  say "building Opus 1.5.2 for ${sdk} (${arch}, target ${DEPLOY_TARGET})..."
  "${CMAKE_BIN}" -S "${OPUS_SRC}" -B "${out}/opus" \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="${sdk}" \
    -DCMAKE_OSX_ARCHITECTURES="${arch}" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="${DEPLOY_TARGET}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DBUILD_SHARED_LIBS=OFF \
    -DBUILD_TESTING=OFF \
    -DOPUS_BUILD_SHARED_LIBRARY=OFF \
    -DOPUS_BUILD_TESTING=OFF \
    -DOPUS_BUILD_PROGRAMS=OFF \
    -DOPUS_DRED=OFF \
    -DOPUS_OSCE=OFF \
    -DOPUS_INSTALL_PKG_CONFIG_MODULE=OFF \
    -DOPUS_INSTALL_CMAKE_CONFIG_MODULE=OFF
  "${CMAKE_BIN}" --build "${out}/opus" --target opus --parallel "${JOBS}"

  [[ -f "${out}/opus/libopus.a" ]] || die "missing Opus artifact: ${out}/opus/libopus.a"
  say "SDK ${sdk} static dependencies ready under ${out}"
}

for sdk in "${SDKS[@]}"; do
  build_for_sdk "${sdk}"
done
