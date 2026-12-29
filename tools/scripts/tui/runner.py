"""Subprocess runner for code_gen.py dry-run validation and meshx.py actions."""

import asyncio
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
from typing import Awaitable, Callable, List, Optional


def _find_esp_export_bat() -> Optional[Path]:
    """Locate ESP-IDF export.bat on Windows if IDF_PATH is not yet active."""
    candidates = [
        os.environ.get("MESHX_ESP_EXPORT", ""),
        r"D:\esp\v5.4.4\esp-idf\export.bat",
    ]
    for raw in candidates:
        if raw and Path(raw).is_file():
            return Path(raw)
    return None


def _find_esp_export_sh() -> Optional[Path]:
    """Locate ESP-IDF export.sh on Linux/POSIX if IDF_PATH is not yet active."""
    home = Path.home()
    candidates = [
        os.environ.get("MESHX_ESP_EXPORT", ""),
        str(home / "esp" / "v5.4.4" / "esp-idf" / "export.sh"),
        str(home / "esp" / "v5.4" / "esp-idf" / "export.sh"),
        str(home / "esp" / "esp-idf" / "export.sh"),
        "/opt/esp/idf/export.sh",
    ]
    for raw in candidates:
        if raw and Path(raw).is_file():
            return Path(raw)
    return None


def check_host_environment(host: str) -> Optional[str]:
    """Return an actionable warning message if the target SDK environment is missing."""
    if host == "esp" and not os.environ.get("IDF_PATH"):
        if os.name == "nt":
            if _find_esp_export_bat() is not None:
                return None
            return r"ESP-IDF environment not active (IDF_PATH missing). Run in CMD: call .\tools\bin\env.bat D:\esp\v5.4.4\esp-idf\export.bat"
        if _find_esp_export_sh() is not None:
            return None
        return "ESP-IDF environment not active (IDF_PATH missing). Run: source tools/bin/env.sh source <esp-idf>/export.sh"
    if host == "zephyr" and not os.environ.get("ZEPHYR_BASE"):
        if os.name == "nt":
            return r"Zephyr environment not active (ZEPHYR_BASE missing). Run in CMD: call .\tools\bin\env_zephyr.bat"
        return "Zephyr environment not active (ZEPHYR_BASE missing). Run: source ./tools/bin/env_zephyr.sh"
    return None


def build_meshx_command(
    repo_root: Path,
    bsp: str,
    host: str,
    build_type: str,
    prod_name: Optional[str],
    action: str,
    port: Optional[str] = None,
    decode: bool = False,
) -> List[str]:
    """Build a meshx.py CLI command list for a given TUI action."""
    cmd = [
        sys.executable,
        "-u",
        str(repo_root / "tools" / "scripts" / "meshx.py"),
        "-B",
        bsp,
        "-H",
        host,
        "--build-type",
        build_type,
    ]
    if prod_name:
        cmd.extend(["-N", prod_name])

    if action == "clean_build":
        cmd.extend(["-b", "-c"])
    elif action == "build":
        cmd.append("-b")
    elif action == "flash":
        cmd.append("-F")
    elif action == "erase":
        cmd.extend(["-E", "all"])
    elif action == "monitor":
        cmd.append("-R")
        if decode:
            cmd.append("--decode")
    elif action == "menuconfig":
        cmd.append("-C")
    else:
        raise ValueError(f"Unsupported action: {action}")

    if port and action in ("flash", "erase", "monitor"):
        cmd.extend(["-P", port])

    if os.name == "nt" and host == "esp" and not os.environ.get("IDF_PATH"):
        export_bat = _find_esp_export_bat()
        if export_bat is not None:
            env_bat = repo_root / "tools" / "bin" / "env.bat"
            meshx_args = subprocess.list2cmdline(["python", *cmd[1:]])
            return ["cmd", "/c", f'call "{env_bat}" "{export_bat}" && {meshx_args}']

    if os.name != "nt" and host == "esp" and not os.environ.get("IDF_PATH"):
        export_sh = _find_esp_export_sh()
        if export_sh is not None:
            env_sh = repo_root / "tools" / "bin" / "env.sh"
            meshx_args = " ".join(shlex.quote(a) for a in ["python3", *cmd[1:]])
            return ["bash", "-lc", f"source {shlex.quote(str(env_sh))} source {shlex.quote(str(export_sh))} && {meshx_args}"]

    return cmd


def validate_codegen_dry_run(
    repo_root: Path,
    prod_profile_path: Path,
    prod_name: str,
) -> tuple[bool, str]:
    """Run code_gen.py into a temporary directory to validate profile & binary size."""
    code_gen = repo_root / "tools" / "scripts" / "code_gen.py"
    with tempfile.TemporaryDirectory() as tmpdir:
        cmd = [
            sys.executable,
            str(code_gen),
            prod_name,
            "--root",
            str(repo_root / "main" / "component" / "meshx"),
            "--config",
            tmpdir,
            "--profile",
            str(prod_profile_path),
        ]
        proc = subprocess.run(
            cmd,
            cwd=str(repo_root),
            capture_output=True,
            text=True,
            check=False,
        )
        output = (proc.stdout or "") + (proc.stderr or "")
        return (proc.returncode == 0, output.strip())


async def stream_command(
    cmd: List[str],
    cwd: Path,
    on_line: Callable[[str], Awaitable[None] | None],
) -> int:
    """Run a command asynchronously and stream combined stdout/stderr lines."""
    proc_env = {k: v for k, v in os.environ.items() if k != "XTENSA_GNU_CONFIG"}
    if len(cmd) == 3 and cmd[0] == "cmd" and cmd[1] == "/c":
        proc = await asyncio.create_subprocess_shell(
            cmd[2],
            cwd=str(cwd),
            env=proc_env,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.STDOUT,
        )
    else:
        proc = await asyncio.create_subprocess_exec(
            *cmd,
            cwd=str(cwd),
            env=proc_env,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.STDOUT,
        )
    assert proc.stdout is not None
    while True:
        raw = await proc.stdout.readline()
        if not raw:
            break
        line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
        res = on_line(line)
        if asyncio.iscoroutine(res):
            await res
    return await proc.wait()
