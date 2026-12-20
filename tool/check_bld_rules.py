#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Pure C/ObjC lexer, dependency isolation, and DM v3.5.1 coding rules for check_bld."""
import posixpath
import re
from pathlib import Path

SERVICE_MODS = {"auth", "env", "display", "sidecar", "power", "kbd", "stream", "input", "audio"}
BIZ_MODS = {"session", "setup"}
NON_FOUNDATION_MODS = SERVICE_MODS | BIZ_MODS

SHELL_ALLOWED_LOCAL = {
    "base/af_rt.h",
    "af_ui_ipc.h",
    "af_modules.h",
    "af_events.h",
    "af_store.h",
    "plat/af_plat.h",
    "plat/af_objc_undef.h",
    "af_shell_app.h",
    "af_shell_arrange.h",
    "af_shell_menu.h",
    "af_shell_win.h",
}
SHELL_ALLOWED_SYS = {
    "dm/type.h",
    "dm/mem.h",
    "dm/log.h",
}

CLIENT_ALLOWED_LOCAL = {
    "base/af_rt.h",
    "base/af_json.h",
    "af_modules.h",
    "af_direct_proto.h",
    "af_vid_udp.h",
    "af_aud_udp.h",
}
CLIENT_ALLOWED_SYS_EXACT = {
    "dm.h",
    "llhttp.h",
    "yyjson.h",
    "opus.h",
    "af_direct_proto.h",
    "af_vid_udp.h",
    "af_aud_udp.h",
}

VIEWER_ALLOWED_LOCAL = {
    "base/af_rt.h",
    "base/af_json.h",
    "af_modules.h",
    "client/af_client.h",
    "af_viewer_plat.h",
    "plat/af_objc_undef.h",
}
VIEWER_ALLOWED_SYS = {
    "dm/type.h",
    "dm/mem.h",
    "dm/log.h",
    "dm/diag.h",
    "dm/sha256.h",
}

LIBSSH2_INC_RE = re.compile(r'^\s*#\s*(?:include|import)\s*[<"]libssh2', re.M | re.I)
EMOJI_RE = re.compile(r"[\U0001F300-\U0001FAFF\u2600-\u27BF]")

APPLE_FW_NAMES = (
    "Foundation|Cocoa|AppKit|CoreGraphics|CoreFoundation|IOBluetooth|CoreBluetooth|"
    "OpenDirectory|Security|WebKit|SystemConfiguration|IOKit|CFNetwork|UIKit|Network|"
    "LocalAuthentication|UserNotifications|ServiceManagement|CoreServices|ApplicationServices|"
    "ScreenCaptureKit|VideoToolbox|CoreMedia|CoreVideo|Carbon|"
    "AudioToolbox|CoreAudio|AVFoundation"
)
APPLE_FW_RE = re.compile(
    rf"(?:^\s*#\s*(?:import|include)\s*<(?:{APPLE_FW_NAMES})/|(?<!\w)@import\s+(?:{APPLE_FW_NAMES})\b)",
    re.M,
)

PRIVATE_API_RE = re.compile(
    r"\b(?:SidecarCore|SidecarDisplayManager|SidecarDevice|"
    r"CGVirtualDisplay|CGVirtualDisplayDescriptor|CGVirtualDisplayMode|CGVirtualDisplaySettings|"
    r"CGSConfigureDisplayMode|CGSGetCurrentDisplayMode|CGSGetDisplayModeDescriptionOfLength|"
    r"CGSMainConnectionID|SLSConfigureDisplayMode)\b|/System/Library/PrivateFrameworks"
)

WIN_HDR_RE = re.compile(
    r'^\s*#\s*(?:include|import)\s*[<"](?:windows\.h|winsock2\.h|d3d11\.h|dxgi[^>"]*\.h|'
    r'mf[^>"]*\.h|windns\.h|shellapi\.h|windows\.graphics\.capture\.h|'
    r'mmdeviceapi\.h|audioclient[^>"]*\.h|audiopolicy\.h|audioclientactivationparams\.h|'
    r'avrt\.h|functiondiscoverykeys_devpkey\.h|dcomp\.h|wincred\.h|webview2\.h)[>"]',
    re.M | re.I,
)

LINUX_HDR_RE = re.compile(
    r'^\s*#\s*(?:include|import)\s*[<"](?:pipewire/[^>"]*|spa/[^>"]*|dbus/[^>"]*|'
    r'va/[^>"]*|libei\.h|avahi-client/[^>"]*|avahi-common/[^>"]*|'
    r'xf86drm\.h|drm_fourcc\.h|gbm\.h|gio/[^>"]*|gtk/[^>"]*|webkit/[^>"]*|'
    r'xkbcommon/[^>"]*|linux/input-event-codes\.h|EGL/[^>"]*|'
    r'libsecret/[^>"]*|wayland-client[^>"]*)[>"]',
    re.M,
)

UV_INC_RE = re.compile(r'^\s*#\s*(?:include|import)\s*[<"]uv(?:\.h|/)', re.M)
DM_INC_RE = re.compile(r'^\s*#\s*(?:include|import)\s*[<"]dm(?:\.h|/)', re.M)
INCLUDE_RE = re.compile(r'^\s*#\s*(include|import)\s*([<"])([^>"]+)[>"]', re.M)

RAW_HEAP_RE = re.compile(r"(?<!\.)(?<!->)\b(malloc|calloc|realloc|free)\s*\(")
BARE_DIR_RE = re.compile(r"(?:[(,]\s*)\b(in|out|io)\b\s+[A-Za-z_]\w*", re.S)
HEADER_DECL_RE = re.compile(
    r"^(?!\s*typedef\b)\s*(?:DM_API\s+)?[A-Za-z_][\w\s\*]*?\b([A-Za-z_]\w*)\s*"
    r"\(([^;{}]*?)\)\s*(?:(?:DM_PRINTF_FMT|__attribute__)\s*\([^;{}]*\)\s*)*;",
    re.M,
)
DM_DIR_RE = re.compile(r"^(?:dm_in|dm_out|dm_io)\b")

_EXTERN_C_OPEN_RE = re.compile(
    r'#\s*ifdef\s+__cplusplus\s+extern\s+"[^"]*"\s*\{\s*#\s*endif', re.S
)
_EXTERN_C_CLOSE_RE = re.compile(
    r"#\s*ifdef\s+__cplusplus\s*\}\s*#\s*endif", re.S
)
_TOK_RE = re.compile(r"@[A-Za-z_]\w*|@|[A-Za-z_]\w*|[{}()\[\];=,:?^+-]")
_CTRL_PARENS_KW = frozenset(("if", "for", "while", "switch"))
_NON_FN_KW = frozenset((
    "if", "for", "while", "switch", "else", "do",
    "struct", "union", "enum", "typedef", "return",
    "NS_ENUM", "NS_OPTIONS", "CF_ENUM", "CF_OPTIONS",
))

MAX_NESTING_DEPTH = 4
MAX_FUNC_PARAMS = 5

# Frozen legacy multi-param functions in src/ (DD v2.1 §8 — ratchet-only at 6, never add!)
LEGACY_MULTI_PARAM_FUNCS = frozenset({
    "af_plat_vd_create",
    "af_plat_run_cmd_cancellable",
    "af_vd_build_modes",
    "af_phys_guard_recover",
    "af_disp_follow_eval",
    "af_disp_scale_fallback_exec",
})

# ISO/IEC 9899:2011 (C11) standard library headers allowed in Apache-2.0 public/proto/af_direct_proto/
C11_STD_HEADERS = frozenset({
    "assert.h", "complex.h", "ctype.h", "errno.h", "fenv.h", "float.h",
    "inttypes.h", "iso646.h", "limits.h", "locale.h", "math.h", "setjmp.h",
    "signal.h", "stdalign.h", "stdarg.h", "stdatomic.h", "stdbool.h",
    "stddef.h", "stdint.h", "stdio.h", "stdlib.h", "stdnoreturn.h",
    "string.h", "tgmath.h", "threads.h", "time.h", "uchar.h", "wchar.h",
    "wctype.h",
})


def lex_c(text: str) -> tuple:
    """Single-pass C/ObjC lexer preserving newlines.

    Returns:
      no_comments: comments replaced by spaces; string/char literals intact.
      code_only:   both comments and contents of string/char literals replaced by spaces.
    """
    n = len(text)
    nc = []
    co = []
    i = 0
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            nc.append("  ")
            co.append("  ")
            i += 2
            while i < n and text[i] != "\n":
                nc.append(" ")
                co.append(" ")
                i += 1
        elif ch == "/" and nxt == "*":
            nc.append("  ")
            co.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    nc.append("  ")
                    co.append("  ")
                    i += 2
                    break
                c = "\n" if text[i] == "\n" else " "
                nc.append(c)
                co.append(c)
                i += 1
        elif ch in ('"', "'"):
            quote = ch
            nc.append(quote)
            co.append(quote)
            i += 1
            while i < n:
                c = text[i]
                if c == "\\" and i + 1 < n:
                    nc.append(c)
                    nc.append(text[i + 1])
                    co.append(" ")
                    co.append("\n" if text[i + 1] == "\n" else " ")
                    i += 2
                    continue
                nc.append(c)
                if c == quote:
                    co.append(quote)
                    i += 1
                    break
                co.append("\n" if c == "\n" else " ")
                i += 1
        else:
            nc.append(ch)
            co.append(ch)
            i += 1
    return "".join(nc), "".join(co)


def strip_extern_c(clean_text: str) -> str:
    """Strip #ifdef __cplusplus extern "C" { ... } #endif preserving line numbers."""
    clean_text = _EXTERN_C_OPEN_RE.sub(lambda m: "\n" * m.group(0).count("\n"), clean_text)
    clean_text = _EXTERN_C_CLOSE_RE.sub(lambda m: "\n" * m.group(0).count("\n"), clean_text)
    return clean_text


def strip_preprocessor(clean_text: str) -> str:
    """Strip preprocessor directive lines (including backslash continuations) preserving line numbers."""
    out = []
    in_pp = False
    for line in clean_text.split("\n"):
        if in_pp:
            out.append("")
            in_pp = line.rstrip().endswith("\\")
        elif line.lstrip().startswith("#"):
            out.append("")
            in_pp = line.rstrip().endswith("\\")
        else:
            out.append(line)
    return "\n".join(out)


def mask_brace_bodies(clean_text: str) -> str:
    """Replace contents inside top-level { ... } with spaces while preserving line numbers."""
    top_chars = []
    bdepth = 0
    for ch in clean_text:
        if ch == "{":
            bdepth += 1
            top_chars.append(" ")
        elif ch == "}":
            bdepth = max(0, bdepth - 1)
            top_chars.append(" ")
        elif bdepth == 0:
            top_chars.append(ch)
        elif ch == "\n":
            top_chars.append("\n")
        else:
            top_chars.append(" ")
    return "".join(top_chars)


def split_params(params: str) -> list:
    """Split a C parameter list by top-level commas (respecting nested function-pointer parens)."""
    parts = []
    depth = 0
    cur = []
    for ch in params:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        parts.append("".join(cur).strip())
    return [pt for pt in parts if pt]


def norm_inc(rel_file: Path, inc: str) -> str:
    if inc.startswith(("../", "./")):
        resolved = posixpath.normpath((rel_file.parent / inc).as_posix())
        return resolved[4:] if resolved.startswith("src/") else resolved
    return inc[4:] if inc.startswith("src/") else inc


def is_func_header(prefix: str) -> bool:
    """Return True iff the top-level text preceding '{' is a C function or ObjC method signature."""
    s = prefix.strip()
    if not s:
        return False
    s = "\n".join(ln for ln in s.splitlines() if not ln.lstrip().startswith("#")).strip()
    if not s:
        return False
    if s.endswith("="):
        return False
    if re.search(r'\bextern\s+"[^"]*"\s*$', s):
        return False
    if re.search(r"(?:^|\n)\s*[+-]\s*\(", s):
        return True
    if s.endswith(")"):
        if re.match(r"^(?:typedef\s+)?(?:struct|enum|union)\b", s) and "(" not in s:
            return False
        if re.match(r"^(?:typedef\s+)?(?:NS_ENUM|NS_OPTIONS)\s*\(", s):
            return False
        return True
    return False


def check_func_lengths(rel: str, raw_text: str, code_only: str, errs: list) -> None:
    raw_lines = raw_text.splitlines()
    depth = 0
    fn_start = None
    fn_exempt = False
    line_no = 1
    seg = []

    for ch in code_only:
        if ch == "\n":
            line_no += 1
            if depth == 0:
                seg.append(ch)
            continue
        if ch == "{":
            if depth == 0:
                header = "".join(seg)
                if is_func_header(header):
                    fn_start = line_no
                    win = "\n".join(raw_lines[max(0, fn_start - 6):fn_start])
                    fn_exempt = "AF_ALLOW_LONG_FUNC" in win
                seg.clear()
            depth += 1
        elif ch == "}":
            if depth > 0:
                depth -= 1
            if depth == 0:
                if fn_start is not None:
                    length = line_no - fn_start + 1
                    if length > 80 and not fn_exempt:
                        errs.append(f"[T-AF-BLD-04] {rel}:{fn_start}: function {length} lines (>80)")
                    fn_start = None
                    fn_exempt = False
                seg.clear()
        elif ch == ";" and depth == 0:
            seg.clear()
        elif depth == 0:
            seg.append(ch)


def _tokenize_c(clean_text: str) -> list:
    tokens = []
    for line_no, line in enumerate(clean_text.split("\n"), 1):
        for m in _TOK_RE.finditer(line):
            tokens.append((m.group(0), line_no))
    return tokens


def _match_open_paren_back(tokens: list, close_idx: int) -> int:
    depth = 0
    for j in range(close_idx, -1, -1):
        t = tokens[j][0]
        if t == ")":
            depth += 1
        elif t == "(":
            depth -= 1
            if depth == 0:
                return j
    return -1


def _match_close_paren_fwd(tokens: list, open_idx: int) -> int:
    depth = 0
    for j in range(open_idx, len(tokens)):
        t = tokens[j][0]
        if t == "(":
            depth += 1
        elif t == ")":
            depth -= 1
            if depth == 0:
                return j
    return -1


def _is_objc_method_open(tokens: list, brace_idx: int) -> tuple:
    """Detect top-level Objective-C method body '{' (preceded by '- (ret)sel...' or '+ (ret)sel...')."""
    j = brace_idx - 1
    while j >= 0:
        t = tokens[j][0]
        if t in (";", "}", "@end"):
            break
        if t in ("@interface", "@protocol"):
            return False, ""
        if t == "@implementation":
            # Skip '@implementation ClassName' (and optional '(Category)')
            k = j + 2
            if k < brace_idx and tokens[k][0] == "(":
                cp = _match_close_paren_fwd(tokens, k)
                if cp != -1:
                    k = cp + 1
            if k + 1 < brace_idx and tokens[k][0] in ("-", "+") and tokens[k + 1][0] == "(":
                cp = _match_close_paren_fwd(tokens, k + 1)
                sel = tokens[cp + 1][0] if (cp != -1 and cp + 1 < brace_idx) else "objc_method"
                return True, sel
            return False, ""
        j -= 1
    start = j + 1
    if start + 1 < brace_idx and tokens[start][0] in ("-", "+") and tokens[start + 1][0] == "(":
        cp = _match_close_paren_fwd(tokens, start + 1)
        sel = tokens[cp + 1][0] if (cp != -1 and cp + 1 < brace_idx) else "objc_method"
        return True, sel
    return False, ""


def _classify_open_brace(tokens: list, i: int, brace_stack: list, is_objc: bool) -> tuple:
    """Classify '{' at tokens[i] as 'fn' / 'ctrl' / 'ctrl_do' / 'init' / 'bare'."""
    if brace_stack and brace_stack[-1] == "init":
        return "init", ""
    prev = tokens[i - 1][0] if i > 0 else ""
    if not brace_stack:
        if prev == ")":
            open_p = _match_open_paren_back(tokens, i - 1)
            if open_p > 0:
                fn_tok = tokens[open_p - 1][0]
                if fn_tok not in _NON_FN_KW and re.match(r"^[A-Za-z_]\w*$", fn_tok):
                    return "fn", fn_tok
        if is_objc:
            ok, sel = _is_objc_method_open(tokens, i)
            if ok:
                return "fn", sel
        return "init", ""
    if prev == "do":
        return "ctrl_do", ""
    if prev == "else":
        return "ctrl", ""
    if prev == ")":
        open_p = _match_open_paren_back(tokens, i - 1)
        if open_p > 0 and tokens[open_p - 1][0] in _CTRL_PARENS_KW:
            return "ctrl", ""
        if is_objc and open_p > 0:
            head = tokens[open_p - 1][0]
            if head in ("@synchronized", "@catch"):
                return "ctrl", ""
            # ObjC block literal: ^(args){...} or ^RetType(args){...}
            for back in range(1, min(5, open_p + 1)):
                bt = tokens[open_p - back][0]
                if bt == "^":
                    return "bare", ""
                if bt in (";", "{", "}", "=", ",", "(", "[", ":"):
                    break
        return "init", ""
    if is_objc:
        if prev == "@":
            return "init", ""
        if prev == "^" or prev in ("@autoreleasepool", "@try", "@finally"):
            return "bare", ""
    if prev in ("=", ",", "(", "[", "?"):
        return "init", ""
    if prev in ("struct", "union", "enum"):
        return "init", ""
    if i >= 2 and tokens[i - 2][0] in ("struct", "union", "enum"):
        return "init", ""
    return "bare", ""


def check_nesting_and_braces(rel: str, code_only: str, is_objc: bool, errs: list) -> None:
    """Enforce T-RULE-09 (control-flow nesting depth <= 4) and T-RULE-10 (mandatory {} on if/else/for/while)."""
    clean = strip_preprocessor(strip_extern_c(code_only))
    tokens = _tokenize_c(clean)
    brace_stack = []
    fn_name = ""
    max_ctrl = 0
    max_line = 0
    ctrl_depth = 0
    last_closed = None
    n = len(tokens)

    for i, (tok, line_no) in enumerate(tokens):
        if tok == "{":
            kind, name = _classify_open_brace(tokens, i, brace_stack, is_objc)
            brace_stack.append(kind)
            if kind == "fn":
                fn_name = name
                max_ctrl = 0
                max_line = line_no
                ctrl_depth = 0
            elif kind in ("ctrl", "ctrl_do"):
                ctrl_depth += 1
                if ctrl_depth > max_ctrl:
                    max_ctrl = ctrl_depth
                    max_line = line_no
            last_closed = None
            continue
        if tok == "}":
            if brace_stack:
                popped = brace_stack.pop()
                last_closed = popped
                if popped in ("ctrl", "ctrl_do"):
                    ctrl_depth = max(0, ctrl_depth - 1)
                elif popped == "fn":
                    if max_ctrl > MAX_NESTING_DEPTH:
                        errs.append(
                            f"[T-RULE-09] {rel}:{max_line}: control-flow nesting depth "
                            f"{max_ctrl} (limit {MAX_NESTING_DEPTH}) in {fn_name}()"
                        )
                    fn_name = ""
                    max_ctrl = 0
                    ctrl_depth = 0
            else:
                last_closed = None
            continue

        in_fn = bool(brace_stack) and brace_stack[0] == "fn" and brace_stack[-1] != "init"
        if not in_fn:
            last_closed = None
            continue

        if tok in ("if", "for", "while"):
            if i + 1 < n and tokens[i + 1][0] == "(":
                close_p = _match_close_paren_fwd(tokens, i + 1)
                if close_p != -1 and close_p + 1 < n:
                    nxt = tokens[close_p + 1][0]
                    if tok == "while" and last_closed == "ctrl_do" and nxt == ";":
                        last_closed = None
                        continue
                    if nxt != "{":
                        errs.append(
                            f"[T-RULE-10] {rel}:{line_no}: braceless '{tok}' statement (must wrap body in {{}})"
                        )
        elif tok == "else":
            if i + 1 < n and tokens[i + 1][0] not in ("{", "if"):
                errs.append(
                    f"[T-RULE-10] {rel}:{line_no}: braceless 'else' statement (must wrap body in {{}})"
                )
        last_closed = None


def check_raw_heap(rel: str, code_only: str, errs: list) -> None:
    """Enforce T-RULE-04: forbid raw malloc/calloc/realloc/free in src/**/*.{c,m} (zero exemptions)."""
    clean = strip_preprocessor(code_only)
    for line_no, ln in enumerate(clean.splitlines(), 1):
        m = RAW_HEAP_RE.search(ln)
        if m:
            errs.append(f"[T-RULE-04] {rel}:{line_no}: raw heap call '{m.group(1)}()' forbidden in src/")


def check_rule_08_bare_dir(rel: str, code_only: str, errs: list) -> None:
    """Enforce T-RULE-08 bare in/out/io prohibition in parameter qualifier position."""
    clean = strip_preprocessor(strip_extern_c(code_only))
    for m in BARE_DIR_RE.finditer(clean):
        line_no = clean.count("\n", 0, m.start()) + 1
        errs.append(
            f"[T-RULE-08] {rel}:{line_no}: bare '{m.group(1)}' parameter qualifier forbidden "
            f"(use dm_{m.group(1)})"
        )


def check_rule_08_header_dirs(rel: str, code_only: str, errs: list) -> None:
    """Enforce T-RULE-08 mandatory dm_in/dm_out/dm_io on public header function declarations."""
    txt = mask_brace_bodies(strip_preprocessor(strip_extern_c(code_only)))
    for m in HEADER_DECL_RE.finditer(txt):
        sig = m.group(0)
        if re.match(r"^\s*extern\b[^;()]*\(\s*\*", sig):
            continue
        name = m.group(1)
        params = m.group(2).strip()
        if name in ("typedef", "return", "if", "for", "while", "switch") or params in ("", "void"):
            continue
        parts = split_params(params)
        missing = [pt for pt in parts if pt != "..." and not DM_DIR_RE.match(pt)]
        if missing:
            line_no = txt.count("\n", 0, m.start()) + 1
            errs.append(
                f"[T-RULE-08] {rel}:{line_no}: {name}() missing dm_in/dm_out/dm_io on {missing[0]!r}"
            )


def check_rule_11_header_params(rel: str, code_only: str, allow_legacy: bool, errs: list) -> None:
    """Enforce T-RULE-11: header function declarations <= 5 params (6 frozen legacy functions in src/)."""
    txt = mask_brace_bodies(strip_preprocessor(strip_extern_c(code_only)))
    for m in HEADER_DECL_RE.finditer(txt):
        sig = m.group(0)
        if re.match(r"^\s*extern\b[^;()]*\(\s*\*", sig):
            continue
        name = m.group(1)
        params = m.group(2).strip()
        if name in ("typedef", "return", "if", "for", "while", "switch") or params in ("", "void"):
            continue
        parts = split_params(params)
        if len(parts) > MAX_FUNC_PARAMS:
            if allow_legacy and name in LEGACY_MULTI_PARAM_FUNCS:
                continue
            line_no = txt.count("\n", 0, m.start()) + 1
            errs.append(
                f"[T-RULE-11] {rel}:{line_no}: {name}() has {len(parts)} params "
                f"(limit {MAX_FUNC_PARAMS}; pack into struct)"
            )


def is_c_or_dm_header(delim: str, target: str) -> bool:
    if delim == '"':
        return True
    return target == "dm.h" or target.startswith(("dm/", "dmc"))


def check_objc_undef(rel: str, no_comments: str, errs: list) -> None:
    """Every Mac .m file that includes any C/dm/dmc header must close them with plat/af_objc_undef.h."""
    saw_c_hdr = False
    saw_undef = False
    for idx, ln in enumerate(no_comments.splitlines(), 1):
        m = INCLUDE_RE.match(ln)
        if not m:
            continue
        kind, delim, target = m.group(1), m.group(2), m.group(3)
        if target.endswith("af_objc_undef.h"):
            saw_undef = True
            continue
        if is_c_or_dm_header(delim, target):
            if kind == "import":
                errs.append(
                    f"[T-AF-BLD-02] {rel}:{idx}: use #include (not #import) for C/DM header '{target}'"
                )
            if saw_undef:
                errs.append(
                    f"[T-AF-BLD-02] {rel}:{idx}: C/DM header '{target}' included after af_objc_undef.h"
                )
                return
            saw_c_hdr = True
        elif kind == "import":
            if saw_c_hdr and not saw_undef:
                errs.append(
                    f"[T-AF-BLD-02] {rel}:{idx}: #import <{target}> before #include \"plat/af_objc_undef.h\""
                )
                return
    if saw_c_hdr and not saw_undef:
        errs.append(f"[T-AF-BLD-02] {rel}: missing #include \"plat/af_objc_undef.h\" after C/DM headers")


def check_deps_for_file(root: Path, rel_path: Path, no_comments: str, errs: list) -> None:
    rel = rel_path.as_posix()
    parts = rel_path.parts
    if not parts:
        return
    top = parts[0]

    for m in INCLUDE_RE.finditer(no_comments):
        _, delim, raw_inc = m.group(1), m.group(2), m.group(3)
        inc = norm_inc(rel_path, raw_inc)
        inc_top = inc.split("/", 1)[0]

        if top == "src":
            sub = parts[1] if len(parts) > 2 else ""
            is_main = rel == "src/main.c"
            is_cli_or_mig = rel in ("src/af_cli.c", "src/af_migrate.c", "src/af_cli.h", "src/af_migrate.h")
            is_foundation = sub in ("plat", "base") or (len(parts) == 2 and not is_main and not is_cli_or_mig)

            if is_foundation:
                if inc_top in NON_FOUNDATION_MODS or inc_top == "shell" or inc.startswith("af_shell_"):
                    errs.append(f"[T-AF-BLD-01] {rel}: foundation cannot include '{raw_inc}'")
            elif sub in SERVICE_MODS:
                if inc_top in BIZ_MODS or inc_top == "shell" or inc.startswith("af_shell_"):
                    errs.append(f"[T-AF-BLD-01] {rel}: service/{sub} cannot include '{raw_inc}'")
                elif inc_top in SERVICE_MODS and inc_top != sub and inc != "auth/af_auth.h":
                    errs.append(
                        f"[T-AF-BLD-01] {rel}: cross-service include forbidden ('{raw_inc}'; only auth/af_auth.h allowed)"
                    )
            elif sub in BIZ_MODS:
                if inc_top == "shell" or inc.startswith("af_shell_"):
                    errs.append(f"[T-AF-BLD-01] {rel}: business/{sub} cannot include shell ('{raw_inc}')")
                elif inc_top in BIZ_MODS and inc_top != sub:
                    errs.append(f"[T-AF-BLD-01] {rel}: business modules cannot include each other ('{raw_inc}')")
            elif sub == "client":
                if delim == '"':
                    if inc in CLIENT_ALLOWED_LOCAL:
                        continue
                    if (
                        "/" not in raw_inc
                        and ".." not in raw_inc
                        and raw_inc.startswith("af_client")
                        and raw_inc.endswith(".h")
                    ):
                        continue
                    if inc.startswith("client/af_client") and inc.endswith(".h") and ".." not in inc:
                        continue
                    errs.append(f"[T-AF-BLD-01] {rel}: src/client cannot include '{raw_inc}'")
                else:
                    if (
                        raw_inc in C11_STD_HEADERS
                        or raw_inc in CLIENT_ALLOWED_SYS_EXACT
                        or raw_inc.startswith(("dm/", "mbedtls/"))
                    ):
                        continue
                    errs.append(f"[T-AF-BLD-01] {rel}: src/client forbidden system header '<{raw_inc}>'")

        elif top == "shell":
            if delim == '"':
                if inc_top in NON_FOUNDATION_MODS:
                    errs.append(f"[T-AF-BLD-01] {rel}: shell cannot include business/service header '{raw_inc}'")
                elif inc in SHELL_ALLOWED_LOCAL:
                    continue
                elif "/" not in raw_inc and ".." not in raw_inc and (root / rel_path.parent / raw_inc).is_file():
                    continue
                else:
                    errs.append(f"[T-AF-BLD-01] {rel}: shell header '{raw_inc}' not in whitelist")
            else:
                if inc_top in NON_FOUNDATION_MODS or raw_inc == "dm.h":
                    errs.append(f"[T-AF-BLD-01] {rel}: shell forbidden system header '<{raw_inc}>'")
                elif raw_inc.startswith(("dm/", "dmc")) and raw_inc not in SHELL_ALLOWED_SYS:
                    errs.append(f"[T-AF-BLD-01] {rel}: shell DM header '<{raw_inc}>' not in whitelist")

        elif top == "viewer":
            if delim == '"':
                v_inc = inc[7:] if inc.startswith("viewer/") else inc
                if inc_top in NON_FOUNDATION_MODS or inc_top in ("shell", "ipad"):
                    errs.append(f"[T-AF-BLD-01] {rel}: viewer cannot include '{raw_inc}'")
                elif inc in VIEWER_ALLOWED_LOCAL or v_inc == "af_viewer_plat.h":
                    continue
                elif "/" not in raw_inc and ".." not in raw_inc and (root / rel_path.parent / raw_inc).is_file():
                    continue
                else:
                    errs.append(f"[T-AF-BLD-01] {rel}: viewer header '{raw_inc}' not in whitelist")
            else:
                if (
                    inc_top in NON_FOUNDATION_MODS
                    or inc_top in ("shell", "ipad")
                    or raw_inc == "dm.h"
                    or raw_inc.lower().startswith("libssh2")
                ):
                    errs.append(f"[T-AF-BLD-01] {rel}: viewer forbidden system header '<{raw_inc}>'")
                elif raw_inc.startswith(("dm/", "dmc")) and raw_inc not in VIEWER_ALLOWED_SYS:
                    errs.append(f"[T-AF-BLD-01] {rel}: viewer DM header '<{raw_inc}>' not in whitelist")


def check_viewer_rules(rel: str, suffix: str, no_comments: str, code_only: str, errs: list) -> None:
    """Enforce viewer/ Apache-2.0 isolation, platform header boundaries, and T-RULE-08/09/10/11."""
    in_win = rel.startswith("viewer/win/")
    in_mac = rel.startswith("viewer/mac/")
    in_lin = rel.startswith("viewer/linux/")
    if suffix == ".m" and not in_mac:
        errs.append(f"[T-AF-BLD-02] {rel}: .m file forbidden outside viewer/mac/")
    if PRIVATE_API_RE.search(no_comments):
        errs.append(f"[T-AF-BLD-02] {rel}: private Apple API forbidden in viewer/")
    if LIBSSH2_INC_RE.search(no_comments):
        errs.append(f"[T-AF-BLD-02] {rel}: libssh2 header forbidden in Apache-2.0 viewer/")
    if not in_mac and APPLE_FW_RE.search(no_comments):
        errs.append(f"[T-AF-BLD-02] {rel}: Apple framework import forbidden outside viewer/mac/")
    if not in_win and WIN_HDR_RE.search(no_comments):
        errs.append(f"[T-WIN-L0-01] {rel}: Windows system header forbidden outside viewer/win/")
    if not in_lin and LINUX_HDR_RE.search(no_comments):
        errs.append(f"[T-LIN-L0-01] {rel}: Linux system header forbidden outside viewer/linux/")
    if suffix == ".m" and in_mac:
        check_objc_undef(rel, no_comments, errs)
    check_rule_08_bare_dir(rel, code_only, errs)
    if suffix == ".h":
        check_rule_08_header_dirs(rel, code_only, errs)
        check_rule_11_header_params(rel, code_only, allow_legacy=False, errs=errs)
    elif suffix in (".c", ".m"):
        check_nesting_and_braces(rel, code_only, suffix == ".m", errs)


def check_shared_ui_optional(root: Path, errs: list) -> None:
    """Validate optional W1 desktop controller UI files (ui/hud.html, ui/shim_desktop.js) when present."""
    hud_html = root / "ui" / "hud.html"
    if hud_html.is_file():
        hb = hud_html.read_bytes()
        if hb.startswith(b"\xef\xbb\xbf"):
            errs.append("[T-AF-BLD-04] ui/hud.html: UTF-8 BOM forbidden")
        if b"\r" in hb:
            errs.append("[T-AF-BLD-04] ui/hud.html: CR/CRLF line ending forbidden (use LF)")
        htxt = hb.decode("utf-8", errors="replace")
        if len(htxt.splitlines()) > 360:
            errs.append(f"[T-AF-BLD-04] ui/hud.html: {len(htxt.splitlines())} lines (>360)")
        for marker in ("__afarHudSync", "__afarHudBanner", "hud_action"):
            if marker not in htxt:
                errs.append(f"[T-AF-BLD-04] ui/hud.html missing contract symbol '{marker}'")
        if EMOJI_RE.search(htxt):
            errs.append("[T-AF-BLD-04] ui/hud.html: emoji forbidden")

    shim_js = root / "ui" / "shim_desktop.js"
    if shim_js.is_file():
        sb = shim_js.read_bytes()
        if sb.startswith(b"\xef\xbb\xbf"):
            errs.append("[T-AF-BLD-04] ui/shim_desktop.js: UTF-8 BOM forbidden")
        if b"\r" in sb:
            errs.append("[T-AF-BLD-04] ui/shim_desktop.js: CR/CRLF line ending forbidden (use LF)")
        stxt = sb.decode("utf-8", errors="replace")
        if len(stxt.splitlines()) > 120:
            errs.append(f"[T-AF-BLD-04] ui/shim_desktop.js: {len(stxt.splitlines())} lines (>120)")
        if "window.__TAURI__" not in stxt:
            errs.append("[T-AF-BLD-04] ui/shim_desktop.js missing contract symbol 'window.__TAURI__'")
