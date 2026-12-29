from pathlib import Path
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

import asyncio
import os
import tui.runner as runner_mod
from tui.runner import build_meshx_command, check_host_environment, stream_command, validate_codegen_dry_run


def test_stream_command_handles_quoted_cmd_c():
    if os.name != "nt":
        return
    lines = []
    rc = asyncio.run(stream_command(["cmd", "/c", 'echo "ok" && exit 0'], REPO_ROOT, lines.append))
    assert rc == 0
    assert any("ok" in line for line in lines)


def test_check_host_environment_detects_missing_sdk(monkeypatch):
    monkeypatch.delenv("IDF_PATH", raising=False)
    monkeypatch.delenv("ZEPHYR_BASE", raising=False)
    monkeypatch.setattr(runner_mod, "_find_esp_export_bat", lambda: None)
    monkeypatch.setattr(runner_mod, "_find_esp_export_sh", lambda: None)
    assert "IDF_PATH" in (check_host_environment("esp") or "")
    assert "ZEPHYR_BASE" in (check_host_environment("zephyr") or "")
    monkeypatch.setenv("IDF_PATH", "D:/esp/v5.4.4/esp-idf")
    assert check_host_environment("esp") is None


def test_validate_codegen_dry_run_succeeds_for_xiao_c3():
    ok, out = validate_codegen_dry_run(
        REPO_ROOT,
        REPO_ROOT / "port" / "bsp" / "xiao_c3" / "prod_profile.yml",
        "4_relay_panel",
    )
    assert ok is True, out


def test_build_meshx_command_variants(monkeypatch):
    monkeypatch.setenv("IDF_PATH", "D:/esp/v5.4.4/esp-idf")
    cmd = build_meshx_command(REPO_ROOT, "xiao_c3", "esp", "Debug", "4_relay_panel", "clean_build")
    assert "-B" in cmd and "xiao_c3" in cmd
    assert "-b" in cmd and "-c" in cmd

    flash_cmd = build_meshx_command(REPO_ROOT, "xiao_c3", "esp", "Release", "all_in_one", "flash", port="COM3")
    assert "-F" in flash_cmd
    assert "-P" in flash_cmd and "COM3" in flash_cmd

    mon_cmd = build_meshx_command(REPO_ROOT, "xiao_c3", "esp", "Debug", "all_in_one", "monitor", port="COM3", decode=True)
    assert "-R" in mon_cmd and "--decode" in mon_cmd

    monkeypatch.delenv("IDF_PATH", raising=False)
    monkeypatch.setattr(runner_mod.os, "name", "nt")
    monkeypatch.setattr(runner_mod, "_find_esp_export_bat", lambda: Path(r"D:\esp\v5.4.4\esp-idf\export.bat"))
    wrapped = build_meshx_command(REPO_ROOT, "xiao_c3", "esp", "Debug", "4_relay_panel", "build")
    assert wrapped[0] == "cmd"
    assert "export.bat" in wrapped[2]

    monkeypatch.setattr(runner_mod.os, "name", "posix")
    monkeypatch.setattr(runner_mod, "_find_esp_export_sh", lambda: Path("/opt/esp/idf/export.sh"))
    wrapped_linux = build_meshx_command(REPO_ROOT, "xiao_c3", "esp", "Debug", "4_relay_panel", "build")
    assert wrapped_linux[:2] == ["bash", "-lc"]
    assert "export.sh" in wrapped_linux[2]
