from pathlib import Path
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

from tui.discovery import discover_bsps, discover_elements, discover_serial_ports


def test_discover_serial_ports_returns_list():
    ports = discover_serial_ports()
    assert isinstance(ports, list)
    for item in ports:
        assert isinstance(item, tuple)
        assert len(item) == 2


def test_discover_elements_reads_model_profile():
    elements = discover_elements(REPO_ROOT)
    assert "relay_server" in elements
    assert "light_cwww_server" in elements
    assert "sensor_server" in elements


def test_discover_bsps_finds_xiao_c3_and_pin_capabilities():
    bsps = discover_bsps(REPO_ROOT)
    assert "xiao_c3" in bsps
    assert ".template_bsp" not in bsps
    xiao = bsps["xiao_c3"]
    assert xiao.board_mcu == "esp32c3"
    assert "esp" in xiao.supported_hosts
    assert "zephyr" in xiao.supported_hosts
    assert 4 in xiao.pins
    assert "GPIO_CAP_PWM" in xiao.pins[4].capabilities


def test_discover_bsps_gracefully_handles_missing_gpio_map(tmp_path):
    bsp_dir = tmp_path / "port" / "bsp" / "custom_board"
    bsp_dir.mkdir(parents=True)
    (bsp_dir / "bsp.cmake").write_text('set(BOARD_NAME "Custom")\nset(BOARD_MCU "esp32")\n', encoding="utf-8")
    bsps = discover_bsps(tmp_path)
    assert "custom_board" in bsps
    assert bsps["custom_board"].pins == {}
