#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Self-test fixtures for tool/check_bld.py (T-AF-BLD-01..04 & T-V6-L0-01..07)."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

_TOOL_DIR = str(Path(__file__).resolve().parent)
if _TOOL_DIR not in sys.path:
    sys.path.insert(0, _TOOL_DIR)


def _write(td: Path, rel: str, content: bytes) -> None:
    p = td / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(content)


def run_self_tests(repo_root: Path, check_repo_fn=None) -> list:
    """Positive & negative fixture tests for T-AF-BLD-01..04 and T-V6-L0-01..07."""
    if check_repo_fn is None:
        from check_bld import check_repo as check_repo_fn

    failures = []
    banner = "/** @file t.c\n *  @brief fixture\n */\n"
    proto_banner = "/** @file p.h\n *  @brief proto fixture\n *  SPDX-License-Identifier: Apache-2.0\n */\n"
    proto_license = (
        "Apache License\nVersion 2.0, January 2004\nhttp://www.apache.org/licenses/\n"
    )

    # Case 1: T-AF-BLD-01 negative (auth -> session, base -> stream, stream -> input, shell bypasses)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/auth/bad.c", (banner + '#include "../session/af_session.h"\n').encode())
        _write(td, "src/base/bad_base.c", (banner + '#include "stream/af_stream.h"\n').encode())
        _write(td, "src/stream/bad_cross.c", (banner + '#include "input/af_input.h"\n').encode())
        _write(td, "src/input/bad_biz.c", (banner + '#include "session/af_session.h"\n').encode())
        _write(td, "src/audio/bad_cross.c", (banner + '#include "stream/af_stream.h"\n').encode())
        _write(td, "src/audio/bad_biz.c", (banner + '#include "session/af_session.h"\n').encode())
        _write(td, "src/base/bad_audio.c", (banner + '#include "audio/af_audio.h"\n').encode())
        _write(td, "shell/bad1.m", (banner + '#import "../src/session/af_session.h"\n#include "plat/af_objc_undef.h"\n').encode())
        _write(td, "shell/bad2.m", (banner + '#include <session/af_session.h>\n#include <dm.h>\n#include "plat/af_objc_undef.h"\n').encode())
        _write(td, "shell/bad3.m", (banner + '#include "../Makefile"\n#include "plat/af_objc_undef.h"\n').encode())
        e = check_repo_fn(td, check_vendor_ui=False)
        for fname in (
            "src/auth/bad.c", "src/base/bad_base.c", "src/stream/bad_cross.c",
            "src/input/bad_biz.c", "src/audio/bad_cross.c", "src/audio/bad_biz.c",
            "src/base/bad_audio.c", "shell/bad1.m", "shell/bad2.m", "shell/bad3.m",
        ):
            if not any(fname in x and "T-AF-BLD-01" in x for x in e):
                failures.append(f"self-test T-AF-BLD-01 missed violation in {fname}: {e}")

    # Case 2: T-AF-BLD-01 positive (shell whitelist, sibling header, stream/input -> base/auth)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "shell/af_shell_int.h", (banner + "void af_sh_int(void);\n").encode())
        _write(
            td,
            "shell/good.m",
            (
                banner
                + '#include <dm/type.h>\n#include <dm/mem.h>\n#include <dm/log.h>\n'
                + '#include "base/af_rt.h"\n#include "af_modules.h"\n#include "af_ui_ipc.h"\n'
                + '#include "af_events.h"\n#include "af_store.h"\n#include "plat/af_plat.h"\n'
                + '#include "af_shell_int.h"\n#include "plat/af_objc_undef.h"\n'
                + '#import <Foundation/Foundation.h>\n'
            ).encode(),
        )
        _write(
            td,
            "src/plat/af_plat.h",
            (banner + "int af_plat_sc_check_signatures(void); /* debug 启动校验 SidecarCore 方法签名 */\n").encode(),
        )
        _write(td, "src/stream/ok_stream.c", (banner + '#include "base/af_https_srv.h"\n#include "auth/af_auth.h"\n').encode())
        _write(td, "src/input/ok_input.c", (banner + '#include "base/af_https_srv.h"\n#include "plat/af_plat.h"\n').encode())
        _write(td, "src/audio/ok_audio.c", (banner + '#include "plat/af_plat.h"\n#include "af_modules.h"\n').encode())
        e = check_repo_fn(td, check_vendor_ui=False)
        if e:
            failures.append(f"self-test T-AF-BLD-01/02 false positive on valid files: {e}")

    # Case 3: T-AF-BLD-02 negative (new Apple frameworks, <uv/...>, private API, missing undef, ipad/core)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/auth/fw.c", (banner + "@import Foundation;\n#include <uv/unix.h>\n").encode())
        _write(td, "src/stream/fw_sc.c", (banner + "#include <ScreenCaptureKit/ScreenCaptureKit.h>\n").encode())
        _write(td, "src/input/fw_carbon.c", (banner + "#include <Carbon/Carbon.h>\n").encode())
        _write(td, "src/base/fw_vt.c", (banner + "#include <VideoToolbox/VideoToolbox.h>\n").encode())
        _write(td, "src/audio/fw_at.c", (banner + "#include <AudioToolbox/AudioToolbox.h>\n").encode())
        _write(td, "src/audio/fw_ca.c", (banner + "#include <CoreAudio/CoreAudio.h>\n").encode())
        _write(td, "src/audio/fw_avf.c", (banner + "@import AVFoundation;\n").encode())
        _write(td, "shell/no_undef.m", (banner + "#include <dm/type.h>\n#import <Foundation/Foundation.h>\n").encode())
        _write(td, "src/plat/priv.m", (banner + '#include "plat/af_plat.h"\n#include "plat/af_objc_undef.h"\n#import <Foundation/Foundation.h>\nvoid f(void){ (void)NSClassFromString(@"SidecarDisplayManager"); }\n').encode())
        _write(td, "ipad/core/bad.m", (banner + "#include <dm/module.h>\n#import <Foundation/Foundation.h>\nvoid f(void){ CGSMainConnectionID(); }\n").encode())
        e = check_repo_fn(td, check_vendor_ui=False)
        checks = [
            ("src/auth/fw.c: Apple framework", "Apple framework/@import in src/auth/fw.c"),
            ("src/stream/fw_sc.c: Apple framework", "ScreenCaptureKit in src/stream/"),
            ("src/input/fw_carbon.c: Apple framework", "Carbon in src/input/"),
            ("src/base/fw_vt.c: Apple framework", "VideoToolbox in src/base/"),
            ("src/audio/fw_at.c: Apple framework", "AudioToolbox in src/audio/"),
            ("src/audio/fw_ca.c: Apple framework", "CoreAudio in src/audio/"),
            ("src/audio/fw_avf.c: Apple framework", "AVFoundation in src/audio/"),
            ("src/auth/fw.c: <uv.h>", "<uv/unix.h>"),
            ("af_objc_undef.h", "missing af_objc_undef.h on <dmc_client.h>"),
            ("src/plat/priv.m", "private API in string literal"),
            ("ipad/core/bad.m: .m file", "ipad/core .m"),
            ("libdm header forbidden", "ipad/core libdm"),
            ("private Apple API forbidden in ipad/", "ipad/ private API"),
        ]
        for needle, label in checks:
            if not any(needle in x for x in e):
                failures.append(f"self-test T-AF-BLD-02 missed {label}: {e}")

    # Case 4: T-AF-BLD-02 real Apple Clang ObjC compile check (macOS with clang only)
    if sys.platform == "darwin" and shutil.which("clang"):
        with tempfile.TemporaryDirectory() as raw_td:
            td = Path(raw_td)
            (td / "plat").mkdir()
            (td / "plat" / "af_objc_undef.h").write_text(
                "#ifdef __OBJC__\n#undef in\n#undef out\n#undef io\n#endif\n", encoding="utf-8"
            )
            (td / "objc_test.m").write_text(
                '#include <dm/type.h>\n'
                '#include "plat/af_objc_undef.h"\n'
                '#import <Foundation/Foundation.h>\n'
                'void af_check_objc(NSArray *arr) { for (id x in arr) { (void)x; } }\n',
                encoding="utf-8",
            )
            r = subprocess.run(
                [
                    "clang", "-x", "objective-c", "-fobjc-arc",
                    "-Wall", "-Wextra", "-Werror", "-fsyntax-only",
                    "-I", str(td),
                    "-I", str(repo_root / "public" / "dm" / "core" / "dm" / "include"),
                    str(td / "objc_test.m"),
                ],
                capture_output=True,
                text=True,
            )
            if r.returncode != 0:
                failures.append(f"self-test T-AF-BLD-02 clang ObjC macro test failed: {r.stderr}")

    # Case 5: T-AF-BLD-04 function length precision
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        body85 = "".join(f"  x += {i};\n" for i in range(85))
        arr90 = "".join(f'  "item{i}",\n' for i in range(90))
        _write(
            td,
            "src/auth/len.c",
            (
                banner
                + f"static const char *g_tbl[] = {{\n{arr90}}};\n"
                + f"/* AF_ALLOW_LONG_FUNC */\nint ok_exempt(void) {{\n  int x = 0;\n  const char *u = \"https://a.b\"; (void)u;\n{body85}  return x;\n}}\n"
                + f"int bad_struct_fn(const struct foo *p) {{\n  (void)p; int x = 0;\n{body85}  return x;\n}}\n"
            ).encode(),
        )
        _write(
            td,
            "src/plat/objc_len.m",
            (
                banner
                + "#import <Foundation/Foundation.h>\n"
                + "@implementation AfHelper\n"
                + f"- (int)firstLongMethod:(int)a {{\n  int x = a;\n{body85}  return x;\n}}\n"
                + "@end\n"
            ).encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        func_errs = [x for x in e if "function" in x and "(>80)" in x]
        if len(func_errs) != 2 or not any("len.c" in x for x in func_errs) or not any("objc_len.m" in x for x in func_errs):
            failures.append(f"self-test T-AF-BLD-04 func length expected 2 errors (bad_struct_fn + firstLongMethod), got: {func_errs}")

    # Case 6: T-AF-BLD-03(L0) 11-file VENDOR lock & T-AF-BLD-04 negative (BOM, CRLF, banner, UI & setup.html)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/auth/crlf.c", b"\xef\xbb\xbfint f(void) { return 0; }\r\n")
        _write(td, "public/dm/core/dm/src/link/link.c", b"tampered\n")
        _write(td, "public/dm/core/dm/src/link/proto/ipc.c", b"ok\n")
        _write(td, "public/dm/core/dm/src/infra/mem.c", b"ok\n")
        _write(
            td,
            "public/dm/VENDOR.txt",
            (
                "sha256 public/dm/core/dm/src/link/link.c " + ("0" * 64) + "\n"
                "sha256 public/dm/core/dm/src/link/proto/ipc.c " + ("0" * 64) + "\n"
                "sha256 public/dm/core/dm/src/infra/mem.c " + ("0" * 64) + "\n"
            ).encode(),
        )
        _write(td, "ui/index.html", b"tampered")
        _write(td, "ui/i18n.js", b"tampered")
        _write(td, "ui/app.js", b"tampered")
        _write(td, "ui/style.css", b"tampered")
        _write(td, "ui/arrange.js", b"tampered")
        _write(td, "ipad/ui/index.html", b"legacy")
        _write(td, "shell/ui/setup.html", "下面 3 项 tampered".encode("utf-8"))
        e = check_repo_fn(td, check_vendor_ui=True)
        for needle in (
            "BOM", "CRLF", "Doxygen", "T-AF-BLD-03",
            "missing required locked files",
            "dm/crypto.h",
            "[T-AF-BLD-04] legacy ipad/ui/ directory must be removed",
            "frozen UI ui/app.js",
            "frozen UI ui/arrange.js",
            "setup.html SHA-256 mismatch",
            "missing shell/ui/arrange.html",
        ):
            if not any(needle in x for x in e):
                failures.append(f"self-test T-AF-BLD-03/04 missed '{needle}': {e}")
        _write(td, "shell/ui/arrange.html", b"\xef\xbb\xbf<html></html>\r\n")
        e2 = check_repo_fn(td, check_vendor_ui=True)
        for needle in (
            "shell/ui/arrange.html: UTF-8 BOM",
            "shell/ui/arrange.html: CR/CRLF",
            "shell/ui/arrange.html missing contract symbol 'afarArrange'",
        ):
            if not any(needle in x for x in e2):
                failures.append(f"self-test T-AF-BLD-04 arrange.html missed '{needle}': {e2}")

    # Case 7: T-RULE-04 raw malloc/calloc/realloc/free (positive + negative)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "src/base/ok_heap.c",
            (
                banner
                + "void ok_fn(void *alc, void *doc, void *ssl, void *p) {\n"
                + "  yyjson_doc_free(doc);\n"
                + "  mbedtls_ssl_free(ssl);\n"
                + "  dm_free(p);\n"
                + "  dm_json_free_str(p);\n"
                + "  CFRelease(p);\n"
                + "  ((struct a *)alc)->free(alc, p);\n"
                + "}\n"
            ).encode(),
        )
        _write(
            td,
            "src/base/bad_heap.c",
            (
                banner
                + "void bad_fn(void) {\n"
                + "  void *a = malloc(16);\n"
                + "  void *b = calloc(1, 16);\n"
                + "  a = realloc(a, 32);\n"
                + "  free(a);\n"
                + "  free(b);\n"
                + "}\n"
            ).encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        if any("ok_heap.c" in x for x in e):
            failures.append(f"self-test T-RULE-04 false positive on ok_heap.c: {e}")
        r04 = [x for x in e if "T-RULE-04" in x and "bad_heap.c" in x]
        if len(r04) != 5:
            failures.append(f"self-test T-RULE-04 expected 5 hits in bad_heap.c, got {len(r04)}: {e}")

    # Case 8: T-RULE-08 bare in/out/io & mandatory dm_in/dm_out/dm_io (excluding Apache-2.0 proto)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "src/stream/ok_dir.h",
            (
                banner
                + "int ok_api(dm_in const uint8_t *in, dm_out uint8_t *out, dm_io size_t *io_len);\n"
            ).encode(),
        )
        _write(
            td,
            "src/plat/ok_objc_in.m",
            (
                banner
                + "#import <Foundation/Foundation.h>\n"
                + "void ok_iter(NSArray *arr) { for (id x in arr) { (void)x; } }\n"
            ).encode(),
        )
        _write(td, "public/proto/af_direct_proto/LICENSE", proto_license.encode())
        _write(
            td,
            "public/proto/af_direct_proto/af_direct_proto.h",
            (
                proto_banner
                + "#include <stddef.h>\n#include <stdint.h>\n"
                + "int proto_ok(const uint8_t *in, size_t len, uint8_t *out);\n"
            ).encode(),
        )
        _write(td, "src/stream/bad_bare.c", (banner + "int f(in int a, out int *b, io int *c) { return a; }\n").encode())
        _write(td, "src/stream/bad_hdr.h", (banner + "int bad_h(int a, out int *b);\n").encode())
        _write(td, "public/dm/core/dm/include/dm/bad_dm.h", (banner + "int dm_bad(in int x);\n").encode())
        e = check_repo_fn(td, check_vendor_ui=False)
        for okf in ("ok_dir.h", "ok_objc_in.m", "af_direct_proto.h"):
            if any(okf in x for x in e):
                failures.append(f"self-test T-RULE-08 false positive on {okf}: {e}")
        for badf in ("bad_bare.c", "bad_hdr.h", "bad_dm.h"):
            if not any(badf in x and "T-RULE-08" in x for x in e):
                failures.append(f"self-test T-RULE-08 missed violation in {badf}: {e}")

    # Case 9: T-RULE-09 (nesting <= 4) & T-RULE-10 (mandatory {}) positive + negative
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "src/input/ok_ctrl.c",
            (
                banner
                + "int ok_ctrl(int a, int b, int c, int d) {\n"
                + "  struct s { int x; struct { int y; } inner; } v = { 1, { 2 } };\n"
                + "  (void)v;\n"
                + "  if (a) {\n"
                + "    for (int i = 0; i < b; i++) {\n"
                + "      while (c > 0) {\n"
                + "        if (d) { c--; } else if (b) { c--; } else { break; }\n"
                + "      }\n"
                + "    }\n"
                + "  }\n"
                + "  do { a--; } while (0);\n"
                + "  return a;\n"
                + "}\n"
            ).encode(),
        )
        _write(
            td,
            "src/input/bad_nest.c",
            (
                banner
                + "int bad_nest(int a) {\n"
                + "  if (a) { if (a) { if (a) { if (a) { if (a) { return 1; } } } } }\n"
                + "  return 0;\n"
                + "}\n"
            ).encode(),
        )
        _write(
            td,
            "src/input/bad_brace.c",
            (
                banner
                + "int bad_brace(int a) {\n"
                + "  if (a) return 1;\n"
                + "  else return 2;\n"
                + "  for (int i = 0; i < a; i++) a--;\n"
                + "  while (a > 0) a--;\n"
                + "  return a;\n"
                + "}\n"
            ).encode(),
        )
        _write(
            td,
            "src/plat/objc_ctrl.m",
            (
                banner
                + "#import <Foundation/Foundation.h>\n"
                + "@implementation AfCtrlTest\n"
                + "- (int)okObjc:(int)a {\n"
                + "  NSDictionary *d = @{ @\"k\": @{ @\"v\": @(a) } };\n"
                + "  (void)d;\n"
                + "  if (a) { return 1; }\n"
                + "  return 0;\n"
                + "}\n"
                + "- (int)badObjc:(int)a {\n"
                + "  if (a) return 1;\n"
                + "  if (a) { if (a) { if (a) { if (a) { if (a) { return 2; } } } } }\n"
                + "  return 0;\n"
                + "}\n"
                + "@end\n"
            ).encode(),
        )
        _write(td, "public/proto/af_direct_proto/LICENSE", proto_license.encode())
        _write(
            td,
            "public/proto/af_direct_proto/proto_bad.c",
            (
                proto_banner
                + "int proto_bad(int a) {\n"
                + "  if (a) return 1;\n"
                + "  if (a) { if (a) { if (a) { if (a) { if (a) { return 2; } } } } }\n"
                + "  return 0;\n"
                + "}\n"
            ).encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        if any("ok_ctrl.c" in x for x in e):
            failures.append(f"self-test T-RULE-09/10 false positive on ok_ctrl.c: {e}")
        if not any("bad_nest.c" in x and "T-RULE-09" in x for x in e):
            failures.append(f"self-test T-RULE-09 missed bad_nest.c: {e}")
        b10 = [x for x in e if "bad_brace.c" in x and "T-RULE-10" in x]
        if len(b10) != 4:
            failures.append(f"self-test T-RULE-10 expected 4 hits in bad_brace.c, got {len(b10)}: {e}")
        if not any("objc_ctrl.m" in x and "T-RULE-09" in x for x in e):
            failures.append(f"self-test T-RULE-09 missed objc_ctrl.m: {e}")
        if not any("objc_ctrl.m" in x and "T-RULE-10" in x for x in e):
            failures.append(f"self-test T-RULE-10 missed objc_ctrl.m: {e}")
        if not any("proto_bad.c" in x and "T-RULE-09" in x for x in e):
            failures.append(f"self-test T-RULE-09 missed proto_bad.c: {e}")
        if not any("proto_bad.c" in x and "T-RULE-10" in x for x in e):
            failures.append(f"self-test T-RULE-10 missed proto_bad.c: {e}")

    # Case 10: T-RULE-11 (<= 5 params + exact 6 frozen legacy whitelist)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "src/display/ok_params.h",
            (
                banner
                + "int ok5(dm_in int a, dm_in int b, dm_in int c, dm_in int d, dm_in int e);\n"
                + "int af_vd_build_modes(dm_in int a, dm_in int b, dm_in int c, dm_in int d, dm_in int e, dm_in int f, dm_in int g, dm_out int *h);\n"
            ).encode(),
        )
        _write(
            td,
            "src/stream/bad_params.h",
            (
                banner
                + "int new_bad6(dm_in int a, dm_in int b, dm_in int c, dm_in int d, dm_in int e, dm_in int f);\n"
            ).encode(),
        )
        _write(td, "public/proto/af_direct_proto/LICENSE", proto_license.encode())
        _write(
            td,
            "public/proto/af_direct_proto/af_direct_proto.h",
            (
                proto_banner
                + "int af_vd_build_modes(int a, int b, int c, int d, int e, int f);\n"
            ).encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        if any("ok_params.h" in x for x in e):
            failures.append(f"self-test T-RULE-11 false positive on ok_params.h: {e}")
        if not any("bad_params.h" in x and "T-RULE-11" in x for x in e):
            failures.append(f"self-test T-RULE-11 missed new_bad6 in bad_params.h: {e}")
        if not any("af_direct_proto.h" in x and "T-RULE-11" in x for x in e):
            failures.append(f"self-test T-RULE-11 missed >5 params in Apache-2.0 proto: {e}")

    # Case 11: Apache-2.0 public/proto/af_direct_proto/ purity (positive + negative)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "public/proto/af_direct_proto/LICENSE", proto_license.encode())
        _write(
            td,
            "public/proto/af_direct_proto/af_direct_proto.h",
            (proto_banner + "#include <stdint.h>\n#include <stddef.h>\nint dp_ok(uint32_t x);\n").encode(),
        )
        _write(
            td,
            "public/proto/af_direct_proto/af_direct_proto.c",
            (proto_banner + '#include "af_direct_proto.h"\n#include <string.h>\nint dp_ok(uint32_t x) { return (int)x; }\n').encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        if e:
            failures.append(f"self-test Apache-2.0 proto false positive on clean proto: {e}")

    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "public/proto/af_direct_proto/iPad_leak.h",
            (
                banner
                + "#include <dm/type.h>\n#include <unistd.h>\n#include <Foundation/Foundation.h>\n"
            ).encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        for needle in (
            "LICENSE missing",
            "forbidden 'ipad'",
            "SPDX-License-Identifier: Apache-2.0",
            "<dm/type.h>",
            "<unistd.h>",
            "<Foundation/Foundation.h>",
        ):
            if not any(needle in x for x in e):
                failures.append(f"self-test Apache-2.0 proto missed '{needle}': {e}")

    # Case 12: ipad/ios/*.swift hygiene (positive + negative)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "ipad/ios/GoodCrypto.swift", ("import Foundation\n" * 10).encode("utf-8"))
        e = check_repo_fn(td, check_vendor_ui=False)
        if e:
            failures.append(f"self-test Swift hygiene false positive on GoodCrypto.swift: {e}")

    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "ipad/ios/BadBomCrlf.swift", b"\xef\xbb\xbfimport Foundation\r\n")
        _write(td, "ipad/ios/TooLong.swift", ("let x = 1\n" * 805).encode("utf-8"))
        e = check_repo_fn(td, check_vendor_ui=False)
        for needle in ("BadBomCrlf.swift: UTF-8 BOM", "BadBomCrlf.swift: CRLF", "TooLong.swift: Swift file 805 lines"):
            if not any(needle in x for x in e):
                failures.append(f"self-test Swift hygiene missed '{needle}': {e}")

    # Case 13: T-WIN-L0-01 Windows header isolation & shell/win whitelist
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/session/bad_win.c", (banner + "#include <windows.h>\n").encode())
        _write(td, "src/audio/bad_mmdev.c", (banner + "#include <mmdeviceapi.h>\n").encode())
        _write(td, "src/audio/bad_audcli.c", (banner + "#include <audioclient.h>\n").encode())
        _write(td, "src/audio/bad_audpol.c", (banner + "#include <audiopolicy.h>\n").encode())
        _write(td, "src/audio/bad_act.c", (banner + "#include <audioclientactivationparams.h>\n").encode())
        _write(td, "src/audio/bad_avrt.c", (banner + "#include <avrt.h>\n").encode())
        _write(td, "src/audio/bad_devpkey.c", (banner + "#include <functiondiscoverykeys_devpkey.h>\n").encode())
        _write(td, "src/plat/win/bad_shell.c", (banner + '#include "../../shell/win/af_win_app.c"\n').encode())
        _write(td, "shell/win/bad_dm.c", (banner + "#include <dm/thread.h>\n").encode())
        _write(
            td,
            "src/plat/win/ok_win.c",
            (banner + "#include <windows.h>\n#include <mmdeviceapi.h>\n#include <audioclient.h>\n").encode(),
        )
        _write(
            td,
            "shell/win/ok_shell.c",
            (banner + '#include <dm/type.h>\n#include "base/af_rt.h"\n#include "af_shell_app.h"\n#include "plat/af_plat.h"\n').encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        for badf, code in (
            ("src/session/bad_win.c", "T-WIN-L0-01"),
            ("src/audio/bad_mmdev.c", "T-WIN-L0-01"),
            ("src/audio/bad_audcli.c", "T-WIN-L0-01"),
            ("src/audio/bad_audpol.c", "T-WIN-L0-01"),
            ("src/audio/bad_act.c", "T-WIN-L0-01"),
            ("src/audio/bad_avrt.c", "T-WIN-L0-01"),
            ("src/audio/bad_devpkey.c", "T-WIN-L0-01"),
            ("src/plat/win/bad_shell.c", "T-AF-BLD-01"),
            ("shell/win/bad_dm.c", "T-AF-BLD-01"),
        ):
            if not any(badf in x and code in x for x in e):
                failures.append(f"self-test T-WIN-L0-01 missed {code} in {badf}: {e}")
        for okf in ("src/plat/win/ok_win.c", "shell/win/ok_shell.c"):
            if any(okf in x for x in e):
                failures.append(f"self-test T-WIN-L0-01 false positive on {okf}: {e}")

    # Cases 14..17: anti-regression gates
    from check_bld import (
        check_dead_exports,
        check_dual_license,
        check_export_oss_sync,
        check_legacy_param_ratchet,
        check_version_and_deploy_target,
        collect_high_water_files,
    )

    # Case 14: T-cross-file version & 27.0 deploy target (positive + negative)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/af_modules.h", b'#define AF_VERSION "0.6.2"\n')
        _write(
            td,
            "shell/Info.mac.plist",
            b"<key>CFBundleShortVersionString</key><string>0.6.2</string>"
            b"<key>CFBundleVersion</key><string>0.6.2</string>"
            b"<key>LSMinimumSystemVersion</key><string>27.0</string>\n",
        )
        _write(
            td,
            "ipad/ios/Info.ios.plist",
            b"<key>CFBundleShortVersionString</key><string>$(MARKETING_VERSION)</string>"
            b"<key>CFBundleVersion</key><string>$(CURRENT_PROJECT_VERSION)</string>"
            b"<key>MinimumOSVersion</key><string>27.0</string>\n",
        )
        _write(
            td,
            "ipad/Afar.xcodeproj/project.pbxproj",
            b"MARKETING_VERSION = 0.6.2;\nCURRENT_PROJECT_VERSION = 1;\n"
            b"IPHONEOS_DEPLOYMENT_TARGET = 27.0;\nMACOSX_DEPLOYMENT_TARGET = 15.0;\n",
        )
        _write(td, "shell/win/afar.manifest", b'<assemblyIdentity version="0.6.2.0" name="Afar.Agent"/>\n')
        _write(td, "driver/win/AfarVDD/AfarVDD.inf", b"DriverVer=12/12/2026,0.6.2.2\n")
        e_ok = []
        check_version_and_deploy_target(td, e_ok)
        if e_ok:
            failures.append(f"self-test T-GATE-01 false positive: {e_ok}")

        _write(td, "shell/win/afar.manifest", b'<assemblyIdentity version="0.6.0.0" name="Afar.Agent"/>\n')
        _write(
            td,
            "ipad/Afar.xcodeproj/project.pbxproj",
            b"MARKETING_VERSION = 0.6.1;\nCURRENT_PROJECT_VERSION = 0;\n"
            b"IPHONEOS_DEPLOYMENT_TARGET = 18.0;\nMACOSX_DEPLOYMENT_TARGET = 15.0;\n",
        )
        e_bad = []
        check_version_and_deploy_target(td, e_bad)
        for needle in ("afar.manifest", "MARKETING_VERSION", "CURRENT_PROJECT_VERSION", "IPHONEOS_DEPLOYMENT_TARGET"):
            if not any(needle in x and "T-GATE-01" in x for x in e_bad):
                failures.append(f"self-test T-GATE-01 missed '{needle}': {e_bad}")

    # Case 15: T-dead export hard gate (FENCE-07 safe, test-only non-blocking, OSS-safe)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "src/mod/af_demo.h",
            (
                banner
                + "void af_live_fn(void);\n"
                + "void af_test_only_fn(void);\n"
                + "void af_demo_set_ops(void);\n"
                + "void af_demo_get_stats(void);\n"
                + "void af_dead_export(void);\n"
            ).encode(),
        )
        _write(
            td,
            "src/mod/af_demo.c",
            (
                banner
                + "void af_live_fn(void) {}\n"
                + "void af_test_only_fn(void) {}\n"
                + "void af_demo_set_ops(void) {}\n"
                + "void af_demo_get_stats(void) {}\n"
                + "void af_dead_export(void) {}\n"
                + "void af_caller(void) { af_live_fn(); }\n"
            ).encode(),
        )
        # OSS tree without test/ must skip cleanly
        e_oss = []
        check_dead_exports(td, e_oss)
        if e_oss:
            failures.append(f"self-test T-GATE-02 should skip when test/ absent: {e_oss}")

        _write(td, "test/unit/t_demo.c", b"void t(void) { af_test_only_fn(); }\n")
        e_full = []
        t_cnt = check_dead_exports(td, e_full)
        if t_cnt != 1:
            failures.append(f"self-test T-GATE-02 expected 1 test-only export, got {t_cnt}")
        if len(e_full) != 1 or "af_dead_export" not in e_full[0]:
            failures.append(f"self-test T-GATE-02 expected only af_dead_export error, got: {e_full}")

    # Case 16: T-LEGACY_MULTI_PARAM_FUNCS one-way ratchet
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(
            td,
            "src/display/ratchet.h",
            (
                banner
                + "int af_keep_six(dm_in int a, dm_in int b, dm_in int c, dm_in int d, dm_in int e, dm_in int f);\n"
                + "int af_now_five(dm_in int a, dm_in int b, dm_in int c, dm_in int d, dm_in int e);\n"
            ).encode(),
        )
        e_ok = []
        check_legacy_param_ratchet(td, e_ok, legacy_set=frozenset({"af_keep_six"}))
        if e_ok:
            failures.append(f"self-test T-GATE-03 false positive: {e_ok}")
        e_bad = []
        check_legacy_param_ratchet(td, e_bad, legacy_set=frozenset({"af_keep_six", "af_now_five", "af_gone"}))
        for needle in ("af_now_five", "af_gone"):
            if not any(needle in x and "T-GATE-03" in x for x in e_bad):
                failures.append(f"self-test T-GATE-03 missed stale entry '{needle}': {e_bad}")

    # Case 17: T-export-oss.sh path sync & 780-800 high-water mark stats
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/ok.c", (banner + "int x;\n" * 785).encode())
        _write(td, "oss/PRIVACY.md", b"ok\n")
        _write(
            td,
            "tool/check_bld.py",
            b"    # 5. Frozen shared UI SHA-256 + legacy ipad/ui/ removal + setup.html contract (T-AF-BLD-04)\n"
            b"    for rel_f, exp_sha in FROZEN_SHARED_UI.items():\n",
        )
        _write(
            td,
            "script/export-oss.sh",
            b'copy_tree "src"\n'
            b'target = (\n'
            b'    "    # 5. Frozen shared UI SHA-256 + legacy ipad/ui/ removal + setup.html contract (T-AF-BLD-04)\\n"\n'
            b'    "    for rel_f, exp_sha in FROZEN_SHARED_UI.items():\\n"\n'
            b')\n'
            b'for req in \\\n  README.md \\\n  PRIVACY.md \\\n  src/ok.c; do\n  echo "$req"\ndone\n',
        )
        e_ok = []
        check_export_oss_sync(td, e_ok)
        if e_ok:
            failures.append(f"self-test T-GATE-04 false positive: {e_ok}")
        hwm = collect_high_water_files(td)
        if len(hwm) != 1 or hwm[0][1] != "src/ok.c":
            failures.append(f"self-test T-GATE-04 high-water stats mismatch: {hwm}")

        _write(
            td,
            "script/export-oss.sh",
            b'copy_tree "missing_dir"\n'
            b'target = (\n    "nonexistent_patch_marker\\n"\n)\n'
            b'for req in \\\n  src/deleted_file.c; do\n  echo "$req"\ndone\n',
        )
        e_bad = []
        check_export_oss_sync(td, e_bad)
        for needle in ("src/deleted_file.c", "missing_dir", "FROZEN_SHARED_UI patch target"):
            if not any(needle in x and "T-GATE-04" in x for x in e_bad):
                failures.append(f"self-test T-GATE-04 missed '{needle}': {e_bad}")

        _write(td, "ipad/LICENSE", b"GNU GENERAL PUBLIC LICENSE\nVersion 3, 29 June 2007\n")
        _write(td, "NOTICE", b"GNU General Public License\nlibssh2 1.11.1\n")
        e_dl_ok = []
        check_dual_license(td, e_dl_ok)
        if e_dl_ok:
            failures.append(f"self-test T-GATE-04 check_dual_license false positive: {e_dl_ok}")
        (td / "ipad" / "LICENSE").unlink()
        _write(td, "NOTICE", b"Apache License 2.0 only\n")
        e_dl_bad = []
        check_dual_license(td, e_dl_bad)
        for needle in ("ipad/LICENSE missing", "NOTICE missing GPL-3.0"):
            if not any(needle in x and "T-GATE-04" in x for x in e_dl_bad):
                failures.append(f"self-test T-GATE-04 check_dual_license missed '{needle}': {e_dl_bad}")

    # Case 18: T-LIN-L0-01 Linux header isolation (src/ only; shell/linux/ allowed GTK/WebKit/GIO)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        _write(td, "src/session/bad_pw.c", (banner + "#include <pipewire/pipewire.h>\n").encode())
        _write(td, "src/audio/bad_spa.c", (banner + "#include <spa/param/audio/format-utils.h>\n").encode())
        _write(td, "src/stream/bad_va.c", (banner + "#include <va/va.h>\n").encode())
        _write(td, "src/input/bad_ei.c", (banner + "#include <libei.h>\n").encode())
        _write(td, "src/base/bad_gio.c", (banner + "#include <gio/gio.h>\n").encode())
        _write(td, "src/plat/linux/bad_shell.c", (banner + '#include "../../shell/linux/af_lin_app.c"\n').encode())
        _write(
            td,
            "src/plat/linux/ok_lin.c",
            (banner + "#include <pipewire/pipewire.h>\n#include <va/va.h>\n#include <libei.h>\n#include <gio/gio.h>\n").encode(),
        )
        _write(
            td,
            "shell/linux/ok_shell.c",
            (
                banner
                + '#include <dm/type.h>\n#include "base/af_rt.h"\n#include "af_shell_app.h"\n#include "plat/af_plat.h"\n'
                + "#include <gio/gio.h>\n#include <gtk/gtk.h>\n#include <webkit/webkit.h>\n"
            ).encode(),
        )
        e = check_repo_fn(td, check_vendor_ui=False)
        for badf, code in (
            ("src/session/bad_pw.c", "T-LIN-L0-01"),
            ("src/audio/bad_spa.c", "T-LIN-L0-01"),
            ("src/stream/bad_va.c", "T-LIN-L0-01"),
            ("src/input/bad_ei.c", "T-LIN-L0-01"),
            ("src/base/bad_gio.c", "T-LIN-L0-01"),
            ("src/plat/linux/bad_shell.c", "T-AF-BLD-01"),
        ):
            if not any(badf in x and code in x for x in e):
                failures.append(f"self-test T-LIN-L0-01 missed {code} in {badf}: {e}")
        for okf in ("src/plat/linux/ok_lin.c", "shell/linux/ok_shell.c"):
            if any(okf in x for x in e):
                failures.append(f"self-test T-LIN-L0-01 false positive on {okf}: {e}")

    # Case 19: src/client/ & viewer/ Apache-2.0 isolation (positive + negative)
    with tempfile.TemporaryDirectory() as raw_td:
        td = Path(raw_td)
        ok_files = {
            "src/client/ok_client.c": (
                '#include "base/af_rt.h"\n#include "af_direct_proto.h"\n#include "af_client_int.h"\n'
                '#include <dm/type.h>\n#include <mbedtls/ssl.h>\n#include <yyjson.h>\n#include <opus.h>\n'
            ),
            "viewer/main_viewer.c": '#include "base/af_rt.h"\n#include "client/af_client.h"\n#include "af_viewer_plat.h"\n#include <dm/log.h>\n',
            "viewer/win/ok_win.c": '#include "../af_viewer_plat.h"\n#include <windows.h>\n#include <dcomp.h>\n',
            "viewer/mac/ok_mac.m": '#include "af_viewer_plat.h"\n#include "plat/af_objc_undef.h"\n#import <Cocoa/Cocoa.h>\n',
            "viewer/linux/ok_lin.c": '#include "af_viewer_plat.h"\n#include <gtk/gtk.h>\n#include <wayland-client.h>\n',
        }
        bad_files = [
            ("src/client/bad_win.c", "#include <windows.h>\n", "T-WIN-L0-01"),
            ("src/client/bad_ssh2.c", "#include <libssh2.h>\n", "T-AF-BLD-02"),
            ("src/client/bad_dep.c", '#include "../session/af_session.h"\n#include "../../viewer/af_viewer_plat.h"\n', "T-AF-BLD-01"),
            ("viewer/bad_dm.c", "#include <dm.h>\n", "T-AF-BLD-01"),
            ("viewer/bad_ssh2.c", "#include <libssh2.h>\n", "T-AF-BLD-02"),
            ("viewer/bad_priv.c", "void f(void) { CGSMainConnectionID(); }\n", "T-AF-BLD-02"),
            ("viewer/bad_os.c", "#include <windows.h>\n", "T-WIN-L0-01"),
            ("viewer/win/bad_apple.c", "#include <Cocoa/Cocoa.h>\n", "T-AF-BLD-02"),
            ("viewer/mac/bad_undef.m", '#include "af_viewer_plat.h"\n#import <Cocoa/Cocoa.h>\n', "af_objc_undef.h"),
        ]
        for rel_f, body in ok_files.items():
            _write(td, rel_f, (banner + body).encode())
        for rel_f, body, _ in bad_files:
            _write(td, rel_f, (banner + body).encode())
        e = check_repo_fn(td, check_vendor_ui=False)
        for okf in ok_files:
            if any(okf in x for x in e):
                failures.append(f"self-test client/viewer false positive on {okf}: {e}")
        for badf, _, code in bad_files:
            if not any(badf in x and code in x for x in e):
                failures.append(f"self-test client/viewer missed {code} in {badf}: {e}")

    return failures


if __name__ == "__main__":
    root = Path(__file__).resolve().parent.parent
    fails = run_self_tests(root)
    if fails:
        for f in fails:
            print(f"ERROR: {f}", file=sys.stderr)
        sys.exit(1)
    print("check_bld_selftest: PASSED")
