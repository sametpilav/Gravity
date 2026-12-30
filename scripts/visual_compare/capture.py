"""Decoupled browser capture ports for gravity_cli and Headless Chrome/Edge."""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

from . import constants as C


@dataclass(frozen=True)
class CaptureResult:
    """Result from capturing a single target in one browser engine."""

    engine: str
    ok: bool
    png_path: str
    wall_ms: float
    exit_code: int
    error: str = ""
    load_ms: float | None = None
    render_ms: float | None = None
    dom_nodes: int | None = None
    display_commands: int | None = None
    js_error: str = ""


class BrowserCapturePort(ABC):
    """Dependency-inversion port for capturing screenshots from any browser engine."""

    @abstractmethod
    def capture(
        self,
        *,
        target: str,
        is_file: bool,
        out_png: pathlib.Path,
        width: int,
        height: int,
        dark: bool,
        scrollbars: bool,
        timeout_s: int,
    ) -> CaptureResult:
        """Render target and save RGBA/RGB PNG to out_png."""


def _kill_process_tree(pid: int) -> None:
    if sys.platform == "win32":
        subprocess.run(
            ["taskkill", "/T", "/F", "/PID", str(pid)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    else:
        try:
            os.kill(pid, 9)
        except OSError:
            pass


def _run_with_tree_kill(cmd: list[str], timeout_s: int) -> tuple[int, str, str, bool]:
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="replace")
    try:
        stdout, stderr = proc.communicate(timeout=timeout_s)
        return proc.returncode, stdout, stderr, False
    except subprocess.TimeoutExpired:
        _kill_process_tree(proc.pid)
        try:
            proc.communicate(timeout=3)
        except Exception:
            pass
        return -1, "", f"Timed out after {timeout_s}s", True


def discover_chromium_binary(preferred: str = "auto") -> tuple[str, str]:
    """Locate Chrome or Edge executable. Returns (engine_label, absolute_path)."""
    pref = preferred.strip().lower()
    if pref not in ("auto", "chrome", "edge"):
        raise ValueError(f"Unsupported browser selector: {preferred!r} (expected auto|chrome|edge)")

    order = ("chrome", "edge") if pref == "auto" else (pref,)
    for kind in order:
        if sys.platform == "win32":
            cands = C.CHROME_WINDOWS_CANDIDATES if kind == "chrome" else C.EDGE_WINDOWS_CANDIDATES
            for path in cands:
                if path and os.path.isfile(path):
                    return kind, path
        else:
            names = C.CHROME_POSIX_NAMES if kind == "chrome" else C.EDGE_POSIX_NAMES
            for name in names:
                found = shutil.which(name)
                if found:
                    return kind, found
    raise FileNotFoundError(f"Could not locate requested headless browser ({preferred})")


def probe_browser_version(binary_path: str) -> str:
    """Best-effort version string probe for metadata reporting."""
    try:
        res = subprocess.run([binary_path, "--version"], capture_output=True, text=True, timeout=5, check=False)
        line = (res.stdout or res.stderr or "").strip().splitlines()
        return line[0] if line else os.path.basename(binary_path)
    except Exception:
        return os.path.basename(binary_path)


class GravityCliCapture(BrowserCapturePort):
    """Capture adapter wrapping gravity_cli."""

    def __init__(self, cli_path: str) -> None:
        self._cli_path = cli_path

    def capture(
        self,
        *,
        target: str,
        is_file: bool,
        out_png: pathlib.Path,
        width: int,
        height: int,
        dark: bool,
        scrollbars: bool,
        timeout_s: int,
    ) -> CaptureResult:
        out_png = out_png.resolve()
        out_png.parent.mkdir(parents=True, exist_ok=True)
        json_path = out_png.with_suffix(".gravity.json")
        cmd = [
            self._cli_path,
            "--html" if is_file else "--url",
            target,
            "--width",
            str(width),
            "--height",
            str(height),
            "--system-font",
            "--enable-js",
            "--wait-ms",
            str(C.DEFAULT_WAIT_MS),
            "--js-timeout-ms",
            str(C.DEFAULT_JS_TIMEOUT_MS),
            "--png",
            str(out_png),
            "--json-report",
            str(json_path),
        ]
        if not is_file:
            cmd.extend([
                "--fetch",
                "--connect-timeout-ms",
                str(C.DEFAULT_CONNECT_TIMEOUT_MS),
                "--transfer-timeout-ms",
                str(C.DEFAULT_TRANSFER_TIMEOUT_MS),
            ])
        if dark:
            cmd.append("--dark")
        if scrollbars:
            cmd.append("--scrollbars")

        t0 = time.perf_counter()
        rc, stdout, stderr, timed_out = _run_with_tree_kill(cmd, timeout_s)
        wall_ms = (time.perf_counter() - t0) * 1000.0

        load_ms: float | None = None
        render_ms: float | None = None
        dom_nodes: int | None = None
        display_commands: int | None = None
        js_error = ""
        if json_path.is_file():
            try:
                data = json.loads(json_path.read_text(encoding="utf-8"))
                load_ms = data.get("load_ms")
                render_ms = data.get("render_ms")
                dom_nodes = data.get("dom_nodes")
                display_commands = data.get("display_commands")
                js_error = str(data.get("js_error") or "")
            except Exception:
                pass

        ok = (rc == 0) and out_png.is_file() and out_png.stat().st_size > 0
        err = ""
        if not ok:
            err = stderr.strip() or stdout.strip() or ("Timed out" if timed_out else f"exit={rc}")
        return CaptureResult(
            engine="gravity",
            ok=ok,
            png_path=str(out_png),
            wall_ms=wall_ms,
            exit_code=rc,
            error=err,
            load_ms=load_ms,
            render_ms=render_ms,
            dom_nodes=dom_nodes,
            display_commands=display_commands,
            js_error=js_error,
        )


class ChromiumHeadlessCapture(BrowserCapturePort):
    """Capture adapter wrapping Headless Chrome or Edge with isolated temp profiles."""

    def __init__(self, engine_label: str, binary_path: str) -> None:
        self._engine = engine_label
        self._binary = binary_path

    @property
    def engine_label(self) -> str:
        return self._engine

    def capture(
        self,
        *,
        target: str,
        is_file: bool,
        out_png: pathlib.Path,
        width: int,
        height: int,
        dark: bool,
        scrollbars: bool,
        timeout_s: int,
    ) -> CaptureResult:
        out_png = out_png.resolve()
        out_png.parent.mkdir(parents=True, exist_ok=True)
        url = pathlib.Path(target).resolve().as_uri() if is_file else target
        profile_dir = tempfile.mkdtemp(prefix=f"gravity_cmp_{self._engine}_")
        try:
            cmd = [
                self._binary,
                "--headless=new",
                f"--user-data-dir={profile_dir}",
                f"--window-size={width},{height}",
                f"--force-device-scale-factor={C.DEFAULT_DEVICE_SCALE_FACTOR}",
                "--disable-gpu",
                "--no-first-run",
                "--no-default-browser-check",
                "--disable-extensions",
                "--disable-background-networking",
                "--disable-sync",
                "--disable-default-apps",
                "--disable-features=HttpsUpgrades,HttpsFirstBalancedModeAutoEnable,HttpsFirstModeV2ForEngagedSites",
                f"--virtual-time-budget={C.DEFAULT_VIRTUAL_TIME_BUDGET_MS}",
                f"--blink-settings=preferredColorScheme={'0' if dark else '1'}",
                f"--screenshot={out_png}",
            ]
            if not scrollbars:
                cmd.append("--hide-scrollbars")
            if dark:
                cmd.append("--force-dark-mode")
            cmd.append(url)

            t0 = time.perf_counter()
            rc, stdout, stderr, timed_out = _run_with_tree_kill(cmd, timeout_s)
            wall_ms = (time.perf_counter() - t0) * 1000.0
            ok = (rc == 0) and out_png.is_file() and out_png.stat().st_size > 0
            err = ""
            if not ok:
                err = stderr.strip() or stdout.strip() or ("Timed out" if timed_out else f"exit={rc}")
            return CaptureResult(
                engine=self._engine,
                ok=ok,
                png_path=str(out_png),
                wall_ms=wall_ms,
                exit_code=rc,
                error=err,
            )
        finally:
            shutil.rmtree(profile_dir, ignore_errors=True)
