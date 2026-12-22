#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Afar_C L0 static gate (T-AF-BLD-01 ~ T-AF-BLD-04 & T-V6-L0-01 ~ T-V6-L0-07).

Enforces:
  - Coding standard: UTF-8 no-BOM, LF, Doxygen @file/@brief, file <=800 lines, func <=80 lines.
  - 3-layer unidirectional dependency (incl. src/base foundation, stream/input services) & shell/ header whitelist.
  - Apple framework (incl. ScreenCaptureKit/VideoToolbox/CoreMedia/CoreVideo/Carbon), private API,
    <uv.h>, ipad/core zero-libdm, and ObjC af_objc_undef.h isolation.
  - DM v2.1.0 coding rules (T-RULE-04/08/09/10/11; 6 frozen legacy multi-param functions in src/).
  - Apache-2.0 public/proto/af_direct_proto/ purity gate.
  - ipad/ios/*.swift basic hygiene (UTF-8 no-BOM, LF, <=800 lines; OSS-safe when ipad/ absent).
  - Self-contained public/dm/VENDOR.txt SHA-256 lock on all 8 upstream files (T-AF-BLD-03 L0).
  - Frozen shared ui/ SHA-256 lock, legacy ipad/ui/ removal & setup.html contract (T-AF-BLD-04).
"""
import hashlib
import os
import re
import sys
from pathlib import Path

_TOOL_DIR = str(Path(__file__).resolve().parent)
if _TOOL_DIR not in sys.path:
    sys.path.insert(0, _TOOL_DIR)

from check_bld_rules import (  # noqa: E402
    APPLE_FW_RE,
    C11_STD_HEADERS,
    DM_INC_RE,
    HEADER_DECL_RE,
    INCLUDE_RE,
    LEGACY_MULTI_PARAM_FUNCS,
    LIBSSH2_INC_RE,
    LINUX_HDR_RE,
    MAX_FUNC_PARAMS,
    PRIVATE_API_RE,
    UV_INC_RE,
    WIN_HDR_RE,
    check_deps_for_file,
    check_func_lengths,
    check_nesting_and_braces,
    check_objc_undef,
    check_raw_heap,
    check_rule_08_bare_dir,
    check_rule_08_header_dirs,
    check_rule_11_header_params,
    check_shared_ui_optional,
    check_viewer_rules,
    lex_c,
    mask_brace_bodies,
    split_params,
    strip_extern_c,
    strip_preprocessor,
)

DEPLOY_TARGET_PRODUCT = "27.0"
FENCE_07_TEST_HOOK_RE = re.compile(r"(?:_set_ops|_set_hooks|_for_test|_get_stats|_test_)")
HIGH_WATER_MIN = 780
HIGH_WATER_MAX = 800

REQUIRED_VENDOR_FILES = {
    "public/dm/CMakeLists.txt",
    "public/dm/core/dm/include/dm.h",
    "public/dm/core/dm/include/dm/version.h",
    "public/dm/core/dm/include/dm/adapter.h",
    "public/dm/core/dm/include/dm/diag.h",
    "public/dm/core/dm/include/dm/link.h",
    "public/dm/core/dm/include/dm/mem.h",
    "public/dm/core/dm/src/link/link.c",
    "public/dm/core/dm/src/link/proto/ipc.c",
    "public/dm/core/dm/src/infra/mem.c",
    "public/dm/core/mbedtls_user_config.h",
    "public/dm/core/mbedtls_win_lock.c",
    "public/dm/core/threading_alt.h",
    "public/dm/ext/crypto/include/dm/crypto.h",
    "public/dm/plug/dm_plug/include/plug_client.h",
}

FROZEN_SHARED_UI = {
    "ui/index.html": "f35ebed702bfcae103402b4ef177ea30fca37da657e53776eb497c3d6a4160c3",
    "ui/i18n.js": "7f80c2d6f2a81c305bfd67a4b442dd70e3468d8bb8364e40480d6f98021ebc81",
    "ui/app.js": "8b3eed3a9fcc9a5e8ff321e7dea46b0a35ffc0744bbd6d25f657de484a5c1e03",
    "ui/style.css": "79fff99879dd9bdce964df98c9b6548bd6267f30e356a1114edbc42210dbcbde",
    "ui/arrange.js": "7790bfabe32d0e017ab935c4a5fa438d839e4feec3928c569da494190679fe55",
}
FROZEN_SETUP_HTML_SHA256 = "8dbee47ddd234cfa0bf13e1765d226e67a02d3c14ed93408bfc8147f1097a579"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def check_direct_proto(root: Path, require_exists: bool, errs: list) -> None:
    """Enforce Apache-2.0 purity, zero DM/OS deps, zero 'ipad' filenames, and T-RULE-09/10/11 on af_direct_proto."""
    proto_dir = root / "public" / "proto" / "af_direct_proto"
    if not proto_dir.is_dir():
        if require_exists:
            errs.append("[T-V6-L0-06] missing Apache-2.0 protocol directory public/proto/af_direct_proto/")
        return

    lic = proto_dir / "LICENSE"
    if not lic.is_file():
        errs.append("[T-V6-L0-06] public/proto/af_direct_proto/LICENSE missing")
    else:
        ltxt = lic.read_text(encoding="utf-8", errors="replace")
        if "Apache License" not in ltxt or "Version 2.0" not in ltxt:
            errs.append("[T-V6-L0-06] public/proto/af_direct_proto/LICENSE missing Apache-2.0 license text")

    proto_abs = os.path.realpath(str(proto_dir))
    for p in sorted(proto_dir.rglob("*")):
        rel = p.relative_to(root).as_posix()
        if "ipad" in p.name.lower():
            errs.append(f"[T-V6-L0-06] {rel}: forbidden 'ipad' substring in Apache-2.0 proto filename")
        if not p.is_file():
            continue
        if p.suffix in (".m", ".mm", ".swift"):
            errs.append(f"[T-V6-L0-06] {rel}: non-C source file forbidden in Apache-2.0 proto directory")
            continue
        if p.suffix not in (".c", ".h"):
            continue

        raw_bytes = p.read_bytes()
        if raw_bytes.startswith(b"\xef\xbb\xbf"):
            errs.append(f"[T-AF-BLD-04] {rel}: UTF-8 BOM forbidden")
        if b"\r\n" in raw_bytes or b"\r" in raw_bytes:
            errs.append(f"[T-AF-BLD-04] {rel}: CRLF/CR line ending forbidden (use LF)")
        text = raw_bytes.decode("utf-8", errors="replace")
        no_comments, code_only = lex_c(text)
        lines = text.splitlines()

        head = "\n".join(lines[:25])
        if "@file" not in head or "@brief" not in head:
            errs.append(f"[T-AF-BLD-04] {rel}: missing Doxygen @file/@brief header banner")
        if "SPDX-License-Identifier: Apache-2.0" not in head:
            errs.append(f"[T-V6-L0-06] {rel}: missing 'SPDX-License-Identifier: Apache-2.0' header")
        if len(lines) > 800 and "AF_ALLOW_LONG_FILE" not in text:
            errs.append(f"[T-AF-BLD-04] {rel}: file {len(lines)} lines (>800)")

        if APPLE_FW_RE.search(no_comments):
            errs.append(f"[T-V6-L0-06] {rel}: Apple framework forbidden in Apache-2.0 proto")
        if PRIVATE_API_RE.search(no_comments):
            errs.append(f"[T-V6-L0-06] {rel}: private Apple API forbidden in Apache-2.0 proto")

        for m in INCLUDE_RE.finditer(no_comments):
            kind, delim, target = m.group(1), m.group(2), m.group(3)
            if kind == "import":
                errs.append(f"[T-V6-L0-06] {rel}: ObjC #import forbidden in Apache-2.0 proto ('{target}')")
                continue
            if delim == "<":
                if target not in C11_STD_HEADERS:
                    errs.append(
                        f"[T-V6-L0-06] {rel}: forbidden non-C11 header '<{target}>' in Apache-2.0 proto"
                    )
            else:
                if target == "dm.h" or target.startswith(("dm/", "uv/", "uv.h")) or ".." in target:
                    errs.append(f"[T-V6-L0-06] {rel}: forbidden include '\"{target}\"' in Apache-2.0 proto")
                    continue
                resolved = os.path.realpath(str(p.parent / target))
                if os.path.commonpath([proto_abs, resolved]) != proto_abs or not Path(resolved).is_file():
                    errs.append(
                        f"[T-V6-L0-06] {rel}: local include '\"{target}\"' escapes Apache-2.0 proto directory"
                    )

        if p.suffix == ".c":
            check_func_lengths(rel, text, code_only, errs)
            check_nesting_and_braces(rel, code_only, False, errs)
        elif p.suffix == ".h":
            check_rule_11_header_params(rel, code_only, allow_legacy=False, errs=errs)


def check_swift_files(root: Path, errs: list) -> None:
    """Basic hygiene scan on ipad/ios/*.swift (UTF-8 no-BOM, LF, <=800 lines; OSS-safe)."""
    ios_dir = root / "ipad" / "ios"
    if not ios_dir.is_dir():
        return
    for p in sorted(ios_dir.rglob("*.swift")):
        if not p.is_file():
            continue
        rel = p.relative_to(root).as_posix()
        raw_bytes = p.read_bytes()
        if raw_bytes.startswith(b"\xef\xbb\xbf"):
            errs.append(f"[T-AF-BLD-04] {rel}: UTF-8 BOM forbidden")
        if b"\r\n" in raw_bytes or b"\r" in raw_bytes:
            errs.append(f"[T-AF-BLD-04] {rel}: CRLF/CR line ending forbidden (use LF)")
        try:
            text = raw_bytes.decode("utf-8")
        except UnicodeDecodeError:
            errs.append(f"[T-AF-BLD-04] {rel}: invalid UTF-8 encoding")
            continue
        line_cnt = len(text.splitlines())
        if line_cnt > 800:
            errs.append(f"[T-AF-BLD-04] {rel}: Swift file {line_cnt} lines (>800)")


def check_dm_rule_08(root: Path, errs: list) -> None:
    """Enforce T-RULE-08 on DM v3.5.1 first-party sources (skipping vendored third-party trees)."""
    dm_root = root / "public" / "dm"
    if not dm_root.is_dir():
        return
    scan_roots = (
        dm_root / "core" / "dm",
        dm_root / "ext" / "crypto",
        dm_root / "ext" / "proc_ext",
        dm_root / "plug" / "dm_plug",
    )
    pub_inc_dirs = (
        dm_root / "core" / "dm" / "include",
        dm_root / "ext" / "crypto" / "include",
        dm_root / "ext" / "proc_ext" / "include",
        dm_root / "plug" / "dm_plug" / "include",
    )
    for base in scan_roots:
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file() or p.suffix not in (".c", ".h"):
                continue
            rel = p.relative_to(root).as_posix()
            text = p.read_text(encoding="utf-8", errors="replace")
            _, code_only = lex_c(text)
            if rel != "public/dm/core/dm/include/dm/adapter.h":
                check_rule_08_bare_dir(rel, code_only, errs)
                if p.suffix == ".h" and any(
                    os.path.commonpath([str(d), str(p)]) == str(d) for d in pub_inc_dirs if d.is_dir()
                ):
                    check_rule_08_header_dirs(rel, code_only, errs)


def _plist_val(txt: str, key: str) -> str:
    m = re.search(rf"<key>{re.escape(key)}</key>\s*<string>([^<]+)</string>", txt)
    return m.group(1).strip() if m else ""


def check_version_and_deploy_target(root: Path, errs: list) -> None:
    """L0 Gate 1: Cross-file AF_VERSION consistency & 27.0 deployment target (OSS-safe)."""
    mod_h = root / "src" / "af_modules.h"
    if not mod_h.is_file():
        return
    m_ver = re.search(r'#\s*define\s+AF_VERSION\s+"(\d+\.\d+\.\d+)"', mod_h.read_text(encoding="utf-8", errors="replace"))
    if not m_ver:
        errs.append("[T-GATE-01] src/af_modules.h missing #define AF_VERSION \"X.Y.Z\"")
        return
    ver = m_ver.group(1)
    ver_prefix = ver + "."
    ver_comma = ver.replace(".", ",") + ","

    for rel, dep_key in (("shell/Info.mac.plist", "LSMinimumSystemVersion"), ("ipad/ios/Info.ios.plist", "MinimumOSVersion")):
        p = root / rel
        if not p.is_file():
            continue
        txt = p.read_text(encoding="utf-8", errors="replace")
        is_ios = rel.endswith("Info.ios.plist")
        for k, xvar in (("CFBundleShortVersionString", "$(MARKETING_VERSION)"), ("CFBundleVersion", "$(CURRENT_PROJECT_VERSION)")):
            got = _plist_val(txt, k)
            allowed = (ver, xvar) if is_ios else (ver,)
            if got not in allowed:
                errs.append(f"[T-GATE-01] {rel}: {k}={got!r} != AF_VERSION {ver!r}")
        dep = _plist_val(txt, dep_key)
        if dep != DEPLOY_TARGET_PRODUCT:
            errs.append(f"[T-GATE-01] {rel}: {dep_key}={dep!r} != {DEPLOY_TARGET_PRODUCT!r}")

    pbx = root / "ipad" / "Afar.xcodeproj" / "project.pbxproj"
    if pbx.is_file():
        ptxt = pbx.read_text(encoding="utf-8", errors="replace")
        for got in sorted(set(re.findall(r"\bMARKETING_VERSION\s*=\s*([^;\s]+)\s*;", ptxt))):
            if got != ver:
                errs.append(f"[T-GATE-01] ipad/Afar.xcodeproj/project.pbxproj: MARKETING_VERSION={got!r} != AF_VERSION {ver!r}")
        for got in sorted(set(re.findall(r"\bCURRENT_PROJECT_VERSION\s*=\s*([^;\s]+)\s*;", ptxt))):
            if got != ver and not re.fullmatch(r"[1-9]\d*", got):
                errs.append(
                    f"[T-GATE-01] ipad/Afar.xcodeproj/project.pbxproj: CURRENT_PROJECT_VERSION={got!r} "
                    f"must be positive integer or AF_VERSION {ver!r}"
                )
        for got in sorted(set(re.findall(r"\bIPHONEOS_DEPLOYMENT_TARGET\s*=\s*([^;\s]+)\s*;", ptxt))):
            if got != DEPLOY_TARGET_PRODUCT:
                errs.append(f"[T-GATE-01] ipad/Afar.xcodeproj/project.pbxproj: IPHONEOS_DEPLOYMENT_TARGET={got!r} != {DEPLOY_TARGET_PRODUCT!r}")
        for got in sorted(set(re.findall(r"\bMACOSX_DEPLOYMENT_TARGET\s*=\s*([^;\s]+)\s*;", ptxt))):
            if got not in ("15.0", DEPLOY_TARGET_PRODUCT):
                errs.append(f"[T-GATE-01] ipad/Afar.xcodeproj/project.pbxproj: unexpected MACOSX_DEPLOYMENT_TARGET={got!r}")

    rc = root / "shell" / "win" / "afar.rc"
    if rc.is_file():
        rtxt = rc.read_text(encoding="utf-8", errors="replace")
        for k in ("FileVersion", "ProductVersion"):
            m = re.search(rf'VALUE\s+"{k}"\s*,\s*"([^"]+)"', rtxt)
            if not m or m.group(1) != ver:
                errs.append(f"[T-GATE-01] shell/win/afar.rc: {k}={m.group(1) if m else ''!r} != AF_VERSION {ver!r}")
        for k in ("FILEVERSION", "PRODUCTVERSION"):
            m = re.search(rf"^\s*{k}\s+([0-9,]+)", rtxt, re.M)
            if not m or not m.group(1).startswith(ver_comma):
                errs.append(f"[T-GATE-01] shell/win/afar.rc: {k}={m.group(1) if m else ''!r} does not match {ver_comma}*")

    man = root / "shell" / "win" / "afar.manifest"
    if man.is_file():
        mtxt = man.read_text(encoding="utf-8", errors="replace")
        m = re.search(r'<assemblyIdentity\b[^>]*name="Afar\.Agent"[^>]*>', mtxt, re.S)
        mv = re.search(r'version="([^"]+)"', m.group(0)) if m else None
        if not mv or not mv.group(1).startswith(ver_prefix):
            errs.append(f"[T-GATE-01] shell/win/afar.manifest: Afar.Agent version={mv.group(1) if mv else ''!r} does not start with {ver_prefix!r}")

    txn = root / "build-res" / "installer-transaction.ps1"
    if txn.is_file():
        m = re.search(r"\$AppVersion\s*=\s*'([^']+)'", txn.read_text(encoding="utf-8", errors="replace"))
        if not m or m.group(1) != ver:
            errs.append(f"[T-GATE-01] build-res/installer-transaction.ps1: AppVersion={m.group(1) if m else ''!r} != AF_VERSION {ver!r}")

    vdd_inf = root / "driver" / "win" / "AfarVDD" / "AfarVDD.inf"
    if vdd_inf.is_file():
        m = re.search(r"DriverVer\s*=\s*[^,\r\n]+,\s*([0-9]+(?:\.[0-9]+){3})", vdd_inf.read_text(encoding="utf-8", errors="replace"))
        if not m or not m.group(1).startswith(ver_prefix):
            errs.append(f"[T-GATE-01] driver/win/AfarVDD/AfarVDD.inf: DriverVer={m.group(1) if m else ''!r} does not start with {ver_prefix!r}")

    vdd_ps = root / "driver" / "win" / "AfarVDD" / "build_vdd.ps1"
    if vdd_ps.is_file():
        m = re.search(r"\$DriverVersion\s*=\s*'([^']+)'", vdd_ps.read_text(encoding="utf-8", errors="replace"))
        if not m or not m.group(1).startswith(ver_prefix):
            errs.append(f"[T-GATE-01] driver/win/AfarVDD/build_vdd.ps1: DriverVersion={m.group(1) if m else ''!r} does not start with {ver_prefix!r}")

    bridge_m = root / "ipad" / "ios" / "AFBridge.m"
    if bridge_m.is_file():
        m = re.search(r'-\s*\(NSString\s*\*\)\s*_reviewAppVersion\b[^}]*?\?\s*v\s*:\s*@"([^"]+)"', bridge_m.read_text(encoding="utf-8", errors="replace"), re.S)
        if m and m.group(1) != ver:
            errs.append(f"[T-GATE-01] ipad/ios/AFBridge.m: _reviewAppVersion fallback {m.group(1)!r} != AF_VERSION {ver!r}")

    oss_sh = root / "script" / "export-oss.sh"
    if oss_sh.is_file():
        otxt = oss_sh.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r"Afar-(\d+\.\d+\.\d+)\.dmg", otxt):
            if m.group(1) != ver:
                errs.append(f"[T-GATE-01] script/export-oss.sh: Afar-{m.group(1)}.dmg != AF_VERSION {ver!r}")
        mt = re.search(r"# Afar · [^\r\n（]*（(?:[^）\r\n]*?·\s*)?v(\d+\.\d+\.\d+)）", otxt)
        if mt and mt.group(1) != ver:
            errs.append(f"[T-GATE-01] script/export-oss.sh: README title v{mt.group(1)} != AF_VERSION {ver!r}")

    deb_sh = root / "packaging" / "linux" / "build_deb.sh"
    if deb_sh.is_file():
        dtxt = deb_sh.read_text(encoding="utf-8", errors="replace")
        m_deb = re.search(r'^\s*AF_DEB_VER(?:_FALLBACK)?="(\d+\.\d+\.\d+)"', dtxt, re.M)
        if m_deb and m_deb.group(1) != ver:
            errs.append(f"[T-GATE-01] packaging/linux/build_deb.sh: version {m_deb.group(1)!r} != AF_VERSION {ver!r}")


def _scan_af_refs(path: Path, ref_bucket: dict) -> None:
    """Count non-definition af_* identifier references in a source file."""
    _, co = lex_c(path.read_text(encoding="utf-8", errors="replace"))
    clean = strip_extern_c(co)
    no_inc = "\n".join("" if re.match(r"^\s*#\s*(?:include|import)\b", ln) else ln for ln in clean.split("\n"))
    defs = {}
    toks = list(re.finditer(r"[A-Za-z_]\w*|[{}()\[\];=]", strip_preprocessor(clean)))
    depth = 0
    for idx, m in enumerate(toks):
        t = m.group(0)
        if t == "{":
            depth += 1
        elif t == "}":
            depth = max(0, depth - 1)
        elif depth == 0 and t.startswith("af_") and idx + 1 < len(toks) and toks[idx + 1].group(0) == "(":
            pd = 0
            j = idx + 1
            while j < len(toks):
                tj = toks[j].group(0)
                if tj == "(":
                    pd += 1
                elif tj == ")":
                    pd -= 1
                    if pd == 0:
                        break
                j += 1
            if j + 1 < len(toks) and toks[j + 1].group(0) == "{":
                defs[t] = defs.get(t, 0) + 1
    tot = {}
    for m in re.finditer(r"\baf_[A-Za-z0-9_]+\b", no_inc):
        t = m.group(0)
        tot[t] = tot.get(t, 0) + 1
    for t, c in tot.items():
        refs = max(0, c - defs.get(t, 0))
        if refs > 0:
            ref_bucket[t] = ref_bucket.get(t, 0) + refs


def check_dead_exports(root: Path, errs: list) -> int:
    """L0 Gate 2: Hard-block 0-prod & 0-test dead exports in complete repo (FENCE-07 safe, OSS-safe)."""
    if not (root / "src").is_dir() or not (root / "test").is_dir():
        return 0
    decls = {}
    for p in sorted((root / "src").rglob("*.h")):
        rel = p.relative_to(root).as_posix()
        _, co = lex_c(p.read_text(encoding="utf-8", errors="replace"))
        txt = mask_brace_bodies(strip_preprocessor(strip_extern_c(co)))
        for m in HEADER_DECL_RE.finditer(txt):
            if re.match(r"^\s*extern\b[^;()]*\(\s*\*", m.group(0)):
                continue
            name = m.group(1)
            if name.startswith("af_") and name not in ("typedef", "return", "if", "for", "while", "switch"):
                decls.setdefault(name, rel)

    prod_refs = {}
    test_refs = {}
    for d in (root / "src", root / "shell", root / "viewer", root / "ipad", root / "driver"):
        if not d.is_dir():
            continue
        for p in d.rglob("*"):
            if not p.is_file():
                continue
            if p.suffix in (".c", ".m", ".mm", ".cpp", ".swift"):
                _scan_af_refs(p, prod_refs)
            elif p.suffix == ".h":
                _, co = lex_c(p.read_text(encoding="utf-8", errors="replace"))
                body = []
                bdepth = 0
                for ch in strip_extern_c(co):
                    if ch == "{":
                        bdepth += 1
                    elif ch == "}":
                        bdepth = max(0, bdepth - 1)
                    elif bdepth > 0:
                        body.append(ch)
                    else:
                        body.append(" ")
                for m in re.finditer(r"\baf_[A-Za-z0-9_]+\b", "".join(body)):
                    prod_refs[m.group(0)] = prod_refs.get(m.group(0), 0) + 1
                for ln in co.splitlines():
                    if re.match(r"^\s*#\s*define\b", ln):
                        for m in re.finditer(r"\baf_[A-Za-z0-9_]+\b", ln):
                            prod_refs[m.group(0)] = prod_refs.get(m.group(0), 0) + 1

    for p in (root / "test").rglob("*"):
        if p.is_file() and p.suffix in (".c", ".m", ".mm", ".cpp", ".swift"):
            _scan_af_refs(p, test_refs)

    test_only_cnt = 0
    for name, rel in sorted(decls.items()):
        rp = prod_refs.get(name, 0)
        rt = test_refs.get(name, 0)
        if rp == 0 and rt == 0:
            if FENCE_07_TEST_HOOK_RE.search(name):
                continue
            errs.append(f"[T-GATE-02] {rel}: dead exported function '{name}' has 0 prod and 0 test references")
        elif rp == 0 and rt > 0:
            test_only_cnt += 1
    return test_only_cnt


def check_legacy_param_ratchet(root: Path, errs: list, legacy_set=None) -> None:
    """L0 Gate 3: One-way ratchet for LEGACY_MULTI_PARAM_FUNCS (error on stale/reduced entries)."""
    src_dir = root / "src"
    if not src_dir.is_dir():
        return
    max_params = {}
    for p in sorted(src_dir.rglob("*.h")):
        _, co = lex_c(p.read_text(encoding="utf-8", errors="replace"))
        txt = mask_brace_bodies(strip_preprocessor(strip_extern_c(co)))
        for m in HEADER_DECL_RE.finditer(txt):
            if re.match(r"^\s*extern\b[^;()]*\(\s*\*", m.group(0)):
                continue
            name = m.group(1)
            params = m.group(2).strip()
            if name in ("typedef", "return", "if", "for", "while", "switch"):
                continue
            cnt = 0 if params in ("", "void") else len(split_params(params))
            if cnt > max_params.get(name, -1):
                max_params[name] = cnt

    targets = LEGACY_MULTI_PARAM_FUNCS if legacy_set is None else legacy_set
    for name in sorted(targets):
        if name not in max_params:
            errs.append(f"[T-GATE-03] stale LEGACY_MULTI_PARAM_FUNCS entry '{name}' (no longer declared in src/)")
        elif max_params[name] <= MAX_FUNC_PARAMS:
            errs.append(
                f"[T-GATE-03] stale LEGACY_MULTI_PARAM_FUNCS entry '{name}' "
                f"(now has {max_params[name]} params <= {MAX_FUNC_PARAMS}; remove from whitelist)"
            )


def check_export_oss_sync(root: Path, errs: list) -> None:
    """L0 Gate 4: Verify script/export-oss.sh paths and check_bld.py patch target stay in sync."""
    oss_sh = root / "script" / "export-oss.sh"
    if not oss_sh.is_file():
        return
    otxt = oss_sh.read_text(encoding="utf-8", errors="replace")

    m_req = re.search(r"for req in\s*\\\s*\n([\s\S]*?);\s*do", otxt)
    if not m_req:
        errs.append("[T-GATE-04] script/export-oss.sh missing 'for req in ...; do' verification list")
    else:
        for raw_ln in m_req.group(1).splitlines():
            item = raw_ln.strip().rstrip("\\").strip()
            if not item or item.startswith("#") or item == "README.md":
                continue
            mapped = f"oss/{item}" if item in ("PRIVACY.md", "SECURITY.md") else item
            if not (root / mapped).is_file():
                errs.append(f"[T-GATE-04] script/export-oss.sh required path missing in repo: {item}")

    for m_ct in re.finditer(r'^\s*copy_tree\s+"([^"]+)"', otxt, re.M):
        d = m_ct.group(1)
        if not (root / d).is_dir():
            errs.append(f"[T-GATE-04] script/export-oss.sh copy_tree directory missing: {d}")

    cb = root / "tool" / "check_bld.py"
    if cb.is_file():
        m_tgt = re.search(r"target\s*=\s*\(\s*\n([\s\S]*?)\n\)", otxt)
        if m_tgt:
            lits = re.findall(r'"((?:[^"\\]|\\.)*)"', m_tgt.group(1))
            needle = "".join(bytes(s, "utf-8").decode("unicode_escape") for s in lits)
            if needle and needle not in cb.read_text(encoding="utf-8", errors="replace"):
                errs.append("[T-GATE-04] script/export-oss.sh FROZEN_SHARED_UI patch target out of sync with tool/check_bld.py")


def check_dual_license(root: Path, errs: list) -> None:
    """Verify ipad/ GPL-3.0 LICENSE and NOTICE dual-license/libssh2 attribution."""
    if not (root / "ipad").is_dir():
        return
    lic, notice = root / "ipad" / "LICENSE", root / "NOTICE"
    ltxt = lic.read_text(encoding="utf-8", errors="replace") if lic.is_file() else ""
    if "GNU GENERAL PUBLIC LICENSE" not in ltxt or "Version 3" not in ltxt:
        errs.append("[T-GATE-04] ipad/LICENSE missing or not GPL-3.0")
    ntxt = notice.read_text(encoding="utf-8", errors="replace") if notice.is_file() else ""
    if notice.is_file() and ("GNU General Public License" not in ntxt or "libssh2" not in ntxt):
        errs.append("[T-GATE-04] NOTICE missing GPL-3.0 or libssh2 attribution")


def collect_high_water_files(root: Path) -> list:
    """L0 Gate 4 stats: List non-driver production/tool files in 780-800 high-water mark."""
    hwm = []
    for base in ("src", "shell", "viewer", "ipad/core", "ipad/ios", "public/proto/af_direct_proto", "tool"):
        d = root / base
        if not d.is_dir():
            continue
        for p in sorted(d.rglob("*")):
            if not p.is_file() or p.suffix not in (".c", ".h", ".m", ".swift", ".py", ".mjs"):
                continue
            n = len(p.read_text(encoding="utf-8", errors="replace").splitlines())
            if HIGH_WATER_MIN <= n <= HIGH_WATER_MAX:
                hwm.append((n, p.relative_to(root).as_posix()))
    hwm.sort(key=lambda x: (-x[0], x[1]))
    return hwm


def check_repo(root: Path, check_vendor_ui: bool = True, stats_out: dict = None) -> list:
    errs = []

    code_roots = [
        root / "src",
        root / "shell",
        root / "viewer",
        root / "ipad" / "core",
        root / "ipad" / "ios",
    ]
    for base in code_roots:
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file() or p.suffix not in (".c", ".h", ".m"):
                continue
            rel_path = p.relative_to(root)
            rel = rel_path.as_posix()
            raw_bytes = p.read_bytes()
            if raw_bytes.startswith(b"\xef\xbb\xbf"):
                errs.append(f"[T-AF-BLD-04] {rel}: UTF-8 BOM forbidden")
            if b"\r" in raw_bytes:
                errs.append(f"[T-AF-BLD-04] {rel}: CR/CRLF line ending forbidden (use LF)")
            text = raw_bytes.decode("utf-8", errors="replace")
            no_comments, code_only = lex_c(text)
            line_cnt = len(text.splitlines())

            # Doxygen banner check
            head = "\n".join(text.splitlines()[:20])
            if "@file" not in head or "@brief" not in head:
                errs.append(f"[T-AF-BLD-04] {rel}: missing Doxygen @file/@brief header banner")

            # File length <= 800
            if line_cnt > 800 and "AF_ALLOW_LONG_FILE" not in text:
                errs.append(f"[T-AF-BLD-04] {rel}: file {line_cnt} lines (>800)")

            if p.suffix in (".c", ".m"):
                check_func_lengths(rel, text, code_only, errs)

            # <uv.h> / <uv/...> zero leak
            if UV_INC_RE.search(no_comments):
                errs.append(f"[T-AF-BLD-02] {rel}: <uv.h> is forbidden outside libdm internals")

            # src/ isolation & DM v2.1.0 coding rules (T-RULE-04/08/09/10/11)
            if rel.startswith("src/"):
                in_plat = rel.startswith("src/plat/")
                in_win_plat = rel.startswith("src/plat/win/")
                in_lin_plat = rel.startswith("src/plat/linux/")
                in_priv = rel.startswith("src/plat/mac/private/")
                if p.suffix == ".m" and not in_plat:
                    errs.append(f"[T-AF-BLD-02] {rel}: .m file forbidden outside src/plat/ and shell/")
                if not in_plat and APPLE_FW_RE.search(no_comments):
                    errs.append(f"[T-AF-BLD-02] {rel}: Apple framework import forbidden outside src/plat/")
                if not in_win_plat and WIN_HDR_RE.search(no_comments):
                    errs.append(f"[T-WIN-L0-01] {rel}: Windows system header forbidden outside src/plat/win/")
                if not in_lin_plat and LINUX_HDR_RE.search(no_comments):
                    errs.append(f"[T-LIN-L0-01] {rel}: Linux system header forbidden outside src/plat/linux/")
                if not in_priv and PRIVATE_API_RE.search(no_comments):
                    errs.append(f"[T-AF-BLD-02] {rel}: private Apple API forbidden outside src/plat/mac/private/")
                if LIBSSH2_INC_RE.search(no_comments):
                    errs.append(f"[T-AF-BLD-02] {rel}: libssh2 header forbidden in Apache-2.0 src/")

                check_rule_08_bare_dir(rel, code_only, errs)
                check_raw_heap(rel, code_only, errs)
                if p.suffix == ".h":
                    check_rule_08_header_dirs(rel, code_only, errs)
                    check_rule_11_header_params(rel, code_only, allow_legacy=True, errs=errs)
                elif p.suffix in (".c", ".m"):
                    check_nesting_and_braces(rel, code_only, p.suffix == ".m", errs)

            # shell/ & ipad/ private API isolation
            if rel.startswith(("shell/", "ipad/")) and PRIVATE_API_RE.search(no_comments):
                errs.append(f"[T-AF-BLD-02] {rel}: private Apple API forbidden in {rel.split('/', 1)[0]}/")
            if rel.startswith("shell/") and LIBSSH2_INC_RE.search(no_comments):
                errs.append(f"[T-AF-BLD-02] {rel}: libssh2 header forbidden in Apache-2.0 shell/")

            # viewer/ Apache-2.0 & platform isolation + T-RULE-08/09/10/11
            if rel.startswith("viewer/"):
                check_viewer_rules(rel, p.suffix, no_comments, code_only, errs)

            # ipad/core/ pure C, zero libdm, zero Apple framework isolation
            if rel.startswith("ipad/core/"):
                if p.suffix == ".m":
                    errs.append(f"[T-AF-BLD-02] {rel}: .m file forbidden in ipad/core/")
                if DM_INC_RE.search(no_comments):
                    errs.append(f"[T-AF-BLD-02] {rel}: libdm header forbidden in ipad/core/")
                if APPLE_FW_RE.search(no_comments):
                    errs.append(f"[T-AF-BLD-02] {rel}: Apple framework forbidden in ipad/core/")

            # ObjC af_objc_undef.h enforcement on Mac .m files
            if p.suffix == ".m" and (rel.startswith("src/plat/") or rel.startswith("shell/")):
                check_objc_undef(rel, no_comments, errs)

            # Layer dependency check
            if rel.startswith(("src/", "shell/", "viewer/")):
                check_deps_for_file(root, rel_path, no_comments, errs)

    # 1b. T-RULE-08 on public/dm/ (explicitly excluding public/proto/af_direct_proto/)
    check_dm_rule_08(root, errs)

    # 1c. Apache-2.0 public/proto/af_direct_proto/ independent purity & T-RULE-09/10/11 gate
    check_direct_proto(root, require_exists=check_vendor_ui, errs=errs)

    # 1d. ipad/ios/*.swift basic hygiene (OSS-safe when ipad/ absent)
    check_swift_files(root, errs)

    # 2. <uv.h> zero leak in DM public headers (whitelist only auto-generated dm/adapter.h)
    dm_inc_dirs = [
        root / "public" / "dm" / "core" / "dm" / "include",
        root / "public" / "dm" / "ext" / "crypto" / "include",
        root / "public" / "dm" / "ext" / "proc_ext" / "include",
        root / "public" / "dm" / "plug" / "dm_plug" / "include",
    ]
    for dm_inc in dm_inc_dirs:
        if not dm_inc.is_dir():
            continue
        for p in sorted(dm_inc.rglob("*.h")):
            rel = p.relative_to(root).as_posix()
            if rel == "public/dm/core/dm/include/dm/adapter.h":
                continue
            nc, _ = lex_c(p.read_text(encoding="utf-8", errors="replace"))
            if UV_INC_RE.search(nc):
                errs.append(f"[T-AF-BLD-02] {rel}: <uv.h> leaked in public dm header")

    # 3. LF & no-BOM check on tool/, test/, CMakeLists.txt, Makefile (if present), build.py
    for extra in [root / "CMakeLists.txt", root / "Makefile", root / "build.py"]:
        if extra.is_file():
            b = extra.read_bytes()
            if b.startswith(b"\xef\xbb\xbf"):
                errs.append(f"[T-AF-BLD-04] {extra.name}: UTF-8 BOM forbidden")
            if b"\r" in b:
                errs.append(f"[T-AF-BLD-04] {extra.name}: CR/CRLF line ending forbidden")
    for sub in ("tool", "test"):
        d = root / sub
        if d.is_dir():
            for p in sorted(d.rglob("*")):
                if p.is_file() and p.suffix in (".c", ".h", ".m", ".py", ".mk"):
                    b = p.read_bytes()
                    if b.startswith(b"\xef\xbb\xbf"):
                        errs.append(f"[T-AF-BLD-04] {p.relative_to(root).as_posix()}: UTF-8 BOM forbidden")
                    if b"\r" in b:
                        errs.append(f"[T-AF-BLD-04] {p.relative_to(root).as_posix()}: CR/CRLF forbidden")

    if not check_vendor_ui:
        return errs

    # 4. Self-contained VENDOR.txt SHA-256 check (T-AF-BLD-03 L0)
    vendor = root / "public" / "dm" / "VENDOR.txt"
    if not vendor.is_file():
        errs.append("[T-AF-BLD-03] missing public/dm/VENDOR.txt")
    else:
        seen = set()
        for ln in vendor.read_text(encoding="utf-8").splitlines():
            m = re.match(r"^sha256\s+(\S+)\s+([0-9a-f]{64})$", ln.strip())
            if not m:
                continue
            rel_f, exp_sha = m.group(1), m.group(2)
            seen.add(rel_f)
            fp = root / rel_f
            if not fp.is_file():
                errs.append(f"[T-AF-BLD-03] VENDOR.txt locked file missing: {rel_f}")
            elif sha256_file(fp) != exp_sha:
                errs.append(f"[T-AF-BLD-03] {rel_f} SHA-256 mismatch (zero-intrusion violated!)")
        missing_req = REQUIRED_VENDOR_FILES - seen
        if missing_req:
            errs.append(f"[T-AF-BLD-03] VENDOR.txt missing required locked files: {sorted(missing_req)}")

    # 5. Frozen shared UI SHA-256 + legacy ipad/ui/ removal + setup.html contract (T-AF-BLD-04)
    if (root / "ipad" / "ui").exists():
        errs.append("[T-AF-BLD-04] legacy ipad/ui/ directory must be removed after migration to ui/")
    for rel_f, exp_sha in FROZEN_SHARED_UI.items():
        fp = root / rel_f
        if not fp.is_file():
            errs.append(f"[T-AF-BLD-04] missing frozen UI file: {rel_f}")
        elif sha256_file(fp) != exp_sha:
            errs.append(f"[T-AF-BLD-04] frozen UI {rel_f} SHA-256 mismatch!")
    check_shared_ui_optional(root, errs)
    hud_p, shim_p = root / "ui" / "hud.html", root / "ui" / "shim_desktop.js"
    for rel_ui, p_ui in (("ui/hud.html", hud_p), ("ui/shim_desktop.js", shim_p)):
        if not p_ui.is_file():
            errs.append(f"[T-AF-BLD-04] missing required W1 UI file: {rel_ui}")
    if hud_p.is_file() and re.search(r"(?:https?://|(?:src|href)\s*=\s*[\"']//)", hud_p.read_text(encoding="utf-8", errors="replace"), re.I):
        errs.append("[T-AF-BLD-04] ui/hud.html: external URL forbidden")
    if shim_p.is_file() and len(shim_p.read_text(encoding="utf-8", errors="replace").splitlines()) > 100:
        errs.append("[T-AF-BLD-04] ui/shim_desktop.js: exceeds 100-line budget")

    setup_html = root / "shell" / "ui" / "setup.html"
    if not setup_html.is_file():
        errs.append("[T-AF-BLD-04] missing shell/ui/setup.html")
    else:
        stxt = setup_html.read_text(encoding="utf-8")
        if "V.helper" in stxt or "重启助手" in stxt:
            errs.append("[T-AF-BLD-04] shell/ui/setup.html still contains removed helper references")
        if "下面 3 项" not in stxt:
            errs.append("[T-AF-BLD-04] shell/ui/setup.html missing '下面 3 项' wording update")
        if sha256_file(setup_html) != FROZEN_SETUP_HTML_SHA256:
            errs.append("[T-AF-BLD-04] shell/ui/setup.html SHA-256 mismatch (unexpected delta from locked v0.6.0 baseline)")

    arrange_html = root / "shell" / "ui" / "arrange.html"
    if not arrange_html.is_file():
        errs.append("[T-AF-BLD-04] missing shell/ui/arrange.html")
    else:
        ab = arrange_html.read_bytes()
        if ab.startswith(b"\xef\xbb\xbf"):
            errs.append("[T-AF-BLD-04] shell/ui/arrange.html: UTF-8 BOM forbidden")
        if b"\r" in ab:
            errs.append("[T-AF-BLD-04] shell/ui/arrange.html: CR/CRLF line ending forbidden (use LF)")
        atxt = ab.decode("utf-8", errors="replace")
        for marker in ("afarArrange", "__afarOnLayout", "__afarSetLang"):
            if marker not in atxt:
                errs.append(f"[T-AF-BLD-04] shell/ui/arrange.html missing contract symbol '{marker}'")

    # 6. anti-regression gates (all guarded for OSS export trees; driver/ 800-line gate stays off)
    check_version_and_deploy_target(root, errs)
    test_only_cnt = check_dead_exports(root, errs)
    if (root / "src" / "af_modules.h").is_file():
        check_legacy_param_ratchet(root, errs)
    check_export_oss_sync(root, errs)
    check_dual_license(root, errs)
    if stats_out is not None:
        stats_out["high_water"] = collect_high_water_files(root)
        stats_out["test_only_exports"] = test_only_cnt

    return errs


def run_self_tests(repo_root: Path) -> list:
    from check_bld_selftest import run_self_tests as _run_self_tests
    return _run_self_tests(repo_root, check_repo_fn=check_repo)


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    do_self = "--self-test" in sys.argv[1:]
    stats = {}

    errs = check_repo(root, check_vendor_ui=True, stats_out=stats)
    if do_self:
        errs.extend(run_self_tests(root))

    if errs:
        for e in errs:
            print(f"ERROR: {e}", file=sys.stderr)
        print(f"check_bld: FAILED ({len(errs)} error(s))", file=sys.stderr)
        return 1

    hwm = stats.get("high_water", [])
    test_only = stats.get("test_only_exports", 0)
    tag = " (repo + self-test fixtures)" if do_self else " (repo)"
    print(f"check_bld: PASSED{tag} [hwm 780-800: {len(hwm)} file(s), test-only exports: {test_only}]")
    return 0


if __name__ == "__main__":
    sys.exit(main())
