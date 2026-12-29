"""BSP, model profile, and GPIO pin-map discovery for MeshX TUI."""

from dataclasses import dataclass, field
from pathlib import Path
import re
from typing import Dict, List, Optional
import yaml


@dataclass
class PinCapability:
    """Hardware pin definition parsed from a BSP's gpio_pin_map.c."""

    logical_name: str
    logical_index: int
    physical_pin: Optional[int]
    label: str
    capabilities: List[str] = field(default_factory=list)


@dataclass
class BspInfo:
    """Metadata and paths for a single BSP under port/bsp/."""

    name: str
    path: Path
    board_name: str
    board_mcu: str
    supported_hosts: List[str]
    prod_profile_path: Path
    pins: Dict[int, PinCapability] = field(default_factory=dict)


def discover_elements(repo_root: Path) -> List[str]:
    """Return available element names from tools/scripts/model_profile.yml."""
    model_path = repo_root / "tools" / "scripts" / "model_profile.yml"
    if not model_path.exists():
        return []
    with open(model_path, "r", encoding="utf-8") as f:
        data = yaml.safe_load(f) or {}
    elements = data.get("elements", {})
    if isinstance(elements, dict):
        return list(elements.keys())
    return []


def _parse_bsp_cmake(cmake_path: Path) -> tuple[str, str, List[str]]:
    """Extract BOARD_NAME, BOARD_MCU, and supported hosts from bsp.cmake."""
    if not cmake_path.exists():
        return ("Unknown", "unknown", ["esp"])
    text = cmake_path.read_text(encoding="utf-8", errors="ignore")
    board_m = re.search(r'set\(\s*BOARD_NAME\s+"([^"]+)"\s*\)', text)
    mcu_m = re.search(r'set\(\s*BOARD_MCU\s+"([^"]+)"\s*\)', text)
    board_name = board_m.group(1) if board_m else cmake_path.parent.name
    board_mcu = mcu_m.group(1) if mcu_m else "unknown"

    hosts: List[str] = []
    if "zephyr" in text.lower():
        hosts.append("zephyr")
    if "esp" in text.lower() or "freertos" in text.lower():
        hosts.append("esp")
    if not hosts:
        hosts = ["esp"]
    return (board_name, board_mcu, sorted(set(hosts)))


def _extract_pin_mappings(text: str) -> tuple[Dict[str, int], List[str]]:
    logical_to_phys: Dict[str, int] = {}
    enum_order: List[str] = []
    l2p_block = re.search(r"logical_to_physical\[\]\s*=\s*\{(.*?)\};", text, re.S)
    if l2p_block:
        for m in re.finditer(r"\[(\w+)\]\s*=\s*(\d+)", l2p_block.group(1)):
            sym, phys = m.group(1), int(m.group(2))
            logical_to_phys[sym] = phys
            if sym not in enum_order:
                enum_order.append(sym)
    return logical_to_phys, enum_order


def _extract_pin_labels(text: str) -> Dict[str, str]:
    pin_labels: Dict[str, str] = {}
    names_block = re.search(r"pin_names\[\]\s*=\s*\{(.*?)\};", text, re.S)
    if names_block:
        for m in re.finditer(r'\[(\w+)\]\s*=\s*"([^"]+)"', names_block.group(1)):
            pin_labels[m.group(1)] = m.group(2)
    return pin_labels


def _extract_pin_capabilities(text: str) -> Dict[str, List[str]]:
    pin_caps: Dict[str, List[str]] = {}
    caps_block = re.search(r"pin_capabilities\[\]\s*=\s*\{(.*?)\};", text, re.S)
    if caps_block:
        for m in re.finditer(r"\[(\w+)\]\s*=\s*([^,\n]+)", caps_block.group(1)):
            pin_caps[m.group(1)] = re.findall(r"GPIO_CAP_[A-Z_]+", m.group(2))
    return pin_caps


def _parse_gpio_pin_map(gpio_dir: Path) -> Dict[int, PinCapability]:
    """Parse logical->physical pins, labels, and GPIO_CAP_* flags from gpio_pin_map.c."""
    c_file = gpio_dir / "gpio_pin_map.c"
    if not c_file.exists():
        return {}

    text = c_file.read_text(encoding="utf-8", errors="ignore")
    logical_to_phys, enum_order = _extract_pin_mappings(text)
    pin_labels = _extract_pin_labels(text)
    pin_caps = _extract_pin_capabilities(text)

    result: Dict[int, PinCapability] = {}
    for idx, sym in enumerate(enum_order):
        phys = logical_to_phys.get(sym)
        if phys is None:
            continue
        result[phys] = PinCapability(
            logical_name=sym,
            logical_index=idx,
            physical_pin=phys,
            label=pin_labels.get(sym, sym),
            capabilities=pin_caps.get(sym, []),
        )
    return result


def discover_bsps(repo_root: Path) -> Dict[str, BspInfo]:
    """Discover all valid BSPs under port/bsp/ (excluding dot-prefixed templates)."""
    bsp_root = repo_root / "port" / "bsp"
    if not bsp_root.exists():
        return {}

    bsps: Dict[str, BspInfo] = {}
    for entry in sorted(bsp_root.iterdir(), key=lambda p: p.name):
        if not entry.is_dir() or entry.name.startswith("."):
            continue
        board_name, board_mcu, hosts = _parse_bsp_cmake(entry / "bsp.cmake")
        pins = _parse_gpio_pin_map(entry / "gpio")
        bsps[entry.name] = BspInfo(
            name=entry.name,
            path=entry,
            board_name=board_name,
            board_mcu=board_mcu,
            supported_hosts=hosts,
            prod_profile_path=entry / "prod_profile.yml",
            pins=pins,
        )
    return bsps


def discover_serial_ports() -> List[tuple[str, str]]:
    """Scan available physical serial/COM ports, returning (device, device) pairs."""
    try:
        import serial.tools.list_ports

        ports = sorted(serial.tools.list_ports.comports(), key=lambda p: p.device)
        filtered = [
            p for p in ports
            if not (p.device.startswith("/dev/ttyS") and (p.hwid or "").lower() == "n/a")
        ]
        return [(p.device, p.device) for p in filtered]
    except Exception:
        return []
