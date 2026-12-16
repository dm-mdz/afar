#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Afar_C unified CMake build, static gate, and CTest runner (macOS / Windows / Linux).

Usage:
  python3 build.py [build] [flags...]     Build libs + afar-agent (default)
  python3 build.py check                  Run L0 static gate & self-test fixtures
  python3 build.py test [filter] [flags]  Build and run CTest suite (default / asan / tsan / aqua / stress)
  python3 build.py clean [all]            Remove current config output (or entire build/)
  python3 build.py help                   Show usage

Flags (any order):
  debug | release | mem | asan | tsan | aqua | stress
"""
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parent
BUILD_ROOT = ROOT_DIR / "build"
FLAGS = {"debug", "release", "mem", "asan", "tsan", "aqua", "stress"}


def say(msg: str) -> None:
    print(f"\x1b[1;34m[af]\x1b[0m {msg}", flush=True)


def fail(msg: str) -> None:
    print(f"\x1b[1;31m[af]\x1b[0m {msg}", file=sys.stderr, flush=True)
    sys.exit(1)


def find_cmake() -> str:
    env_cmake = os.environ.get("CMAKE")
    if env_cmake and Path(env_cmake).is_file():
        return env_cmake
    found = shutil.which("cmake")
    if found:
        return found
    for alt in (
        "/opt/homebrew/bin/cmake",
        "/usr/local/bin/cmake",
        r"C:\Program Files\CMake\bin\cmake.exe",
    ):
        if Path(alt).is_file():
            return alt
    fail("cmake not found in PATH (set CMAKE=/path/to/cmake or install CMake)")
    return ""


def find_ctest(cmake_bin: str) -> str:
    exe = "ctest.exe" if sys.platform == "win32" else "ctest"
    cand = Path(cmake_bin).with_name(exe)
    if cand.is_file():
        return str(cand)
    return shutil.which("ctest") or exe


def find_msvc_env() -> tuple:
    """Locate VS 2022 Build Tools vcvars64.bat and Ninja on Windows, returning (env_dict, ninja_path)."""
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    vs_root = None
    if vswhere.is_file():
        out = subprocess.check_output(
            [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
            text=True,
        ).strip()
        if out:
            vs_root = Path(out)
    if vs_root is None:
        for cand in (
            Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"),
            Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community"),
            Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional"),
            Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise"),
        ):
            if cand.is_dir():
                vs_root = cand
                break
    if vs_root is None:
        fail("Visual Studio 2022 Build Tools not found; install C++ Desktop build tools")
    vcvars = vs_root / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    if not vcvars.is_file():
        fail(f"vcvars64.bat not found under {vs_root}")
    cmd = f'cmd.exe /d /s /c "call "{vcvars}" >nul && set"'
    raw = subprocess.check_output(cmd, text=True, errors="replace")
    env = os.environ.copy()
    for line in raw.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            if k:
                env[k] = v
    ninja = shutil.which("ninja", path=env.get("PATH", ""))
    if not ninja:
        vs_ninja = vs_root / "Common7" / "IDE" / "CommonExtensions" / "Microsoft" / "CMake" / "Ninja" / "ninja.exe"
        if vs_ninja.is_file():
            ninja = str(vs_ninja)
    if not ninja:
        fail("ninja.exe not found in PATH or VS 2022 installation")
    env["VSLANG"] = "1033"
    return env, ninja


class Config:
    def __init__(self, flags: set):
        self.mode = "release" if "release" in flags else "debug"
        self.mem = "mem" in flags
        self.asan = "asan" in flags
        self.tsan = "tsan" in flags
        self.aqua = "aqua" in flags
        self.stress = "stress" in flags
        if self.asan and self.tsan:
            fail("asan and tsan are mutually exclusive; run them separately")
        if self.aqua and self.stress:
            fail("aqua and stress are mutually exclusive; run them separately")
        if self.mem:
            say("note: DM v3.5.1 SLUB leak tracking is always enabled")
        self.is_win = sys.platform == "win32"
        self.is_linux = sys.platform.startswith("linux")
        self.os_target = "windows" if self.is_win else ("linux" if self.is_linux else "darwin")
        suffix = ""
        if self.mem:
            suffix += "-mem"
        if self.asan:
            suffix += "-asan"
        if self.tsan:
            suffix += "-tsan"
        if self.stress:
            suffix += "-stress"
        if self.aqua:
            suffix += "-aqua"
        if self.is_win:
            self.out = BUILD_ROOT / f"{self.mode}{suffix}"
        else:
            self.out = BUILD_ROOT / f"{self.os_target}-{self.mode}{suffix}"
        self.out_rel = self.out.relative_to(ROOT_DIR).as_posix()
        self.log_dir = self.out / "log"
        self.cmake = find_cmake()
        self.ctest = find_ctest(self.cmake)
        self.jobs = os.environ.get("JOBS") or str(os.cpu_count() or 4)
        self.win_env = None
        self.ninja = None


def run_logged(cfg: Config, name: str, args: list, env: dict = None) -> None:
    cfg.log_dir.mkdir(parents=True, exist_ok=True)
    logfile = cfg.log_dir / f"{name}.log"
    p = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    assert p.stdout is not None
    with open(logfile, "wb") as lf:
        for line in p.stdout:
            lf.write(line)
            sys.stdout.buffer.write(line)
            sys.stdout.buffer.flush()
        rc = p.wait()
    if rc != 0:
        fail(f"{name} failed (exit {rc}); log: {logfile}")


def cmake_ensure_configured(cfg: Config, build_tests: bool) -> None:
    cmake_type = "Release" if cfg.mode == "release" else "Debug"
    env = None
    if cfg.is_win:
        if cfg.win_env is None:
            cfg.win_env, cfg.ninja = find_msvc_env()
        env = cfg.win_env
        gen = ["-G", "Ninja", f"-DCMAKE_MAKE_PROGRAM={cfg.ninja}", "-DCMAKE_C_COMPILER=cl"]
    else:
        gen = ["-G", "Ninja"] if shutil.which("ninja") else []

    args = [
        cfg.cmake, *gen,
        "-S", str(ROOT_DIR),
        "-B", str(cfg.out),
        f"-DCMAKE_BUILD_TYPE={cmake_type}",
        f"-DAF_BUILD_TESTS={'ON' if build_tests else 'OFF'}",
        f"-DAF_ASAN={'ON' if cfg.asan else 'OFF'}",
        f"-DAF_TSAN={'ON' if cfg.tsan else 'OFF'}",
        f"-DAF_AQUA={'ON' if cfg.aqua else 'OFF'}",
        f"-DAF_STRESS={'ON' if cfg.stress else 'OFF'}",
    ]
    w0 = os.environ.get("AF_WAVE0_ONLY")
    w0_on = w0 is not None and w0.strip().lower() in ("1", "on", "true", "yes")
    args.append(f"-DAF_WAVE0_ONLY={'ON' if w0_on else 'OFF'}")

    say(f"configuring {cfg.os_target} CMake ({cmake_type}) -> {cfg.out_rel}")
    run_logged(cfg, "cmake-configure", args, env=env)


def cmd_check() -> None:
    say("running L0 static gate (tool/check_bld.py)...")
    r = subprocess.run([sys.executable, str(ROOT_DIR / "tool" / "check_bld.py"), "--self-test"])
    if r.returncode != 0:
        fail("L0 static gate failed")
    say("L0 static gate PASSED")


def cmd_build(cfg: Config) -> None:
    cmake_ensure_configured(cfg, build_tests=False)
    say(f"building afar-agent -> {cfg.out_rel}")
    run_logged(
        cfg,
        "build",
        [cfg.cmake, "--build", str(cfg.out), "--target", "afar-agent", "-j", cfg.jobs],
        env=cfg.win_env,
    )
    say("build PASSED")


def cmd_test(cfg: Config, filters: list) -> None:
    cmake_ensure_configured(cfg, build_tests=True)
    say(f"building {cfg.os_target} targets & tests -> {cfg.out_rel}")
    run_logged(
        cfg,
        "build-tests",
        [cfg.cmake, "--build", str(cfg.out), "-j", cfg.jobs],
        env=cfg.win_env,
    )
    timeout = os.environ.get("TEST_TIMEOUT", "300")
    c_args = [cfg.ctest, "--test-dir", str(cfg.out), "--output-on-failure", "--timeout", timeout]
    if filters:
        c_args.extend(["-R", "|".join(filters)])
    elif cfg.aqua:
        c_args.extend(["-R", "^test_aqua_"])
    elif cfg.stress:
        c_args.extend(["-R", "^test_stress$"])
    else:
        c_args.extend(["-E", "^(test_aqua_|test_stress$)"])

    env = (cfg.win_env or os.environ).copy()
    if cfg.asan:
        leak_flag = "0" if sys.platform == "darwin" else "1"
        env.setdefault("ASAN_OPTIONS", f"detect_leaks={leak_flag}:abort_on_error=1")
        env.setdefault("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1")
    if cfg.tsan:
        env.setdefault("TSAN_OPTIONS", "halt_on_error=1")

    say(f"running {cfg.os_target} CTest suite...")
    t0 = time.monotonic()
    r = subprocess.run(c_args, cwd=str(ROOT_DIR), env=env)
    dt = time.monotonic() - t0
    if r.returncode != 0:
        fail(f"{cfg.os_target} CTest suite failed (exit {r.returncode}) in {dt:.2f}s")
    say(f"{cfg.os_target} CTest suite PASSED in {dt:.2f}s")


def cmd_clean(cfg: Config, rest: list) -> None:
    if rest and rest[0] == "all":
        shutil.rmtree(BUILD_ROOT, ignore_errors=True)
        say("cleaned build/")
    else:
        shutil.rmtree(cfg.out, ignore_errors=True)
        say(f"cleaned {cfg.out_rel}")


def main() -> None:
    raw = sys.argv[1:]
    flags = {a for a in raw if a in FLAGS}
    pos = [a for a in raw if a not in FLAGS]
    cmd = pos[0] if pos else "build"
    rest = pos[1:]

    if cmd in ("help", "-h", "--help"):
        print(__doc__)
        return
    if cmd == "check":
        cmd_check()
        return
    cfg = Config(flags)
    if cmd == "build":
        cmd_build(cfg)
    elif cmd == "test":
        cmd_test(cfg, rest)
    elif cmd == "clean":
        cmd_clean(cfg, rest)
    else:
        fail(f"unknown command: {cmd}")


if __name__ == "__main__":
    main()
