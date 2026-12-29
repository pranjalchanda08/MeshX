"""Load, mutate, validate, and save MeshX prod_profile.yml files."""

from copy import deepcopy
from dataclasses import dataclass, field
from pathlib import Path
import re
from typing import Any, Dict, List, Optional
import uuid as uuid_lib
import yaml

from .discovery import BspInfo

KNOWN_COMPONENTS = ["gpio", "pwm", "gpio_runtime", "io_abstraction"]
KNOWN_TEST_FLAGS = ["virtual_topo", "unit_test", "gpio_test_api"]
VALID_GPIO_MODES = [
    "input",
    "output",
    "input_output",
    "open_drain",
    "open_drain_input_output",
    "pwm_output",
]
VALID_PULLS = ["none", "pull_up", "pull_down", "pull_up_down"]
VALID_DRIVES = ["weak", "medium", "strong", "max_strong"]
VALID_TRIGGERS = [
    "disabled",
    "positive_edge",
    "negative_edge",
    "any_edge",
    "low_level",
    "high_level",
]


@dataclass
class ValidationIssue:
    """Single validation warning or error for a product profile."""

    severity: str  # "error" or "warning"
    message: str


def _parse_int(val: Any, default: int = 0) -> int:
    if isinstance(val, int):
        return val
    if isinstance(val, str):
        return int(val, 0)
    return default


class ProfileStore:
    """Manages loading, editing, validating, and saving a BSP's prod_profile.yml."""

    def __init__(self, path: Path, data: Optional[Dict[str, Any]] = None) -> None:
        self.path = path
        self.data: Dict[str, Any] = data if data is not None else {"prod": {"cid": 0x7908, "products": []}}
        self.dirty = False

    @classmethod
    def load(cls, path: Path) -> "ProfileStore":
        if not path.exists():
            return cls(path)
        with open(path, "r", encoding="utf-8") as f:
            raw = yaml.safe_load(f) or {}
        if "prod" not in raw or not isinstance(raw["prod"], dict):
            raw["prod"] = {"cid": 0x7908, "products": []}
        if "products" not in raw["prod"] or not isinstance(raw["prod"]["products"], list):
            raw["prod"]["products"] = []
        return cls(path, raw)

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with open(self.path, "w", encoding="utf-8") as f:
            yaml.safe_dump(self.data, f, sort_keys=False, default_flow_style=False)
        self.dirty = False

    @property
    def cid(self) -> int:
        return _parse_int(self.data["prod"].get("cid", 0x7908), 0x7908)

    @cid.setter
    def cid(self, value: int) -> None:
        self.data["prod"]["cid"] = value
        self.dirty = True

    @property
    def mgmt_uuid(self) -> str:
        return str(self.data["prod"].get("mgmt_uuid", ""))

    @mgmt_uuid.setter
    def mgmt_uuid(self, value: str) -> None:
        if value.strip():
            self.data["prod"]["mgmt_uuid"] = value.strip()
        else:
            self.data["prod"].pop("mgmt_uuid", None)
        self.dirty = True

    def list_products(self) -> List[str]:
        return [p["name"] for p in self.data["prod"]["products"] if "name" in p]

    def get_product(self, name: str) -> Optional[Dict[str, Any]]:
        for p in self.data["prod"]["products"]:
            if p.get("name") == name:
                return p
        return None

    def add_product(self, name: str, pid: int, clone_from: Optional[str] = None) -> Dict[str, Any]:
        if self.get_product(name) is not None:
            raise ValueError(f"Product '{name}' already exists.")
        if clone_from:
            src = self.get_product(clone_from)
            if src is None:
                raise ValueError(f"Source product '{clone_from}' not found.")
            prod = deepcopy(src)
            prod["name"] = name
            prod["pid"] = pid
        else:
            prod = {
                "name": name,
                "pid": pid,
                "uuid": uuid_lib.uuid4().hex,
                "elements": [{"relay_server": 1}],
            }
        self.data["prod"]["products"].append(prod)
        self.dirty = True
        return prod

    def delete_product(self, name: str) -> bool:
        products = self.data["prod"]["products"]
        for i, p in enumerate(products):
            if p.get("name") == name:
                products.pop(i)
                self.dirty = True
                return True
        return False

    @staticmethod
    def get_elements(product: Dict[str, Any]) -> List[tuple[str, int]]:
        items: List[tuple[str, int]] = []
        for entry in product.get("elements", []) or []:
            if isinstance(entry, dict):
                for k, v in entry.items():
                    items.append((str(k), int(v)))
        return items

    def set_elements(self, product: Dict[str, Any], elements: List[tuple[str, int]]) -> None:
        product["elements"] = [{name: int(count)} for name, count in elements if int(count) > 0]
        self.dirty = True

    @staticmethod
    def get_components(product: Dict[str, Any]) -> Dict[str, bool]:
        result = {c: False for c in KNOWN_COMPONENTS}
        for comp in product.get("components", []) or []:
            if isinstance(comp, dict):
                for k, v in comp.items():
                    result[str(k)] = bool(v)
            elif isinstance(comp, str):
                result[comp] = True
        return result

    def set_components(self, product: Dict[str, Any], flags: Dict[str, bool]) -> None:
        enabled = [{k: 1} for k, v in flags.items() if v]
        if enabled:
            product["components"] = enabled
        else:
            product.pop("components", None)
        self.dirty = True

    @staticmethod
    def get_test_flags(product: Dict[str, Any]) -> Dict[str, bool]:
        result = {t: False for t in KNOWN_TEST_FLAGS}
        test_sec = product.get("test", {})
        if isinstance(test_sec, dict):
            for k in KNOWN_TEST_FLAGS:
                if k in test_sec:
                    result[k] = bool(test_sec[k])
        return result

    def set_test_flags(self, product: Dict[str, Any], flags: Dict[str, bool]) -> None:
        enabled = {k: 1 for k, v in flags.items() if v}
        if enabled:
            product["test"] = enabled
        else:
            product.pop("test", None)
        self.dirty = True

    @staticmethod
    def get_gpio_pins(product: Dict[str, Any]) -> List[Dict[str, Any]]:
        gpio = product.get("gpio", {})
        if isinstance(gpio, dict) and isinstance(gpio.get("pins"), list):
            return gpio["pins"]
        return []

    def set_gpio_pins(self, product: Dict[str, Any], pins: List[Dict[str, Any]]) -> None:
        gpio = product.setdefault("gpio", {})
        gpio["pins"] = pins
        self.dirty = True

    @staticmethod
    def get_io_bindings(product: Dict[str, Any]) -> List[Dict[str, Any]]:
        gpio = product.get("gpio", {})
        if isinstance(gpio, dict) and isinstance(gpio.get("bindings"), list):
            return gpio["bindings"]
        return []

    def set_io_bindings(self, product: Dict[str, Any], bindings: List[Dict[str, Any]]) -> None:
        gpio = product.setdefault("gpio", {})
        if bindings:
            gpio["bindings"] = bindings
        else:
            gpio.pop("bindings", None)
        self.dirty = True

    def validate_product(
        self,
        product: Dict[str, Any],
        available_elements: List[str],
        bsp: Optional[BspInfo] = None,
    ) -> List[ValidationIssue]:
        issues: List[ValidationIssue] = []
        name = product.get("name", "")
        if not name or not re.match(r"^[A-Za-z0-9_.-]+$", str(name)):
            issues.append(ValidationIssue("error", "Product name must be non-empty alphanumeric/underscore/dash."))

        elements = self.get_elements(product)
        if not elements:
            issues.append(ValidationIssue("error", "Product must define at least one element."))
        total_el_count = 0
        for el_name, count in elements:
            if available_elements and el_name not in available_elements:
                issues.append(ValidationIssue("warning", f"Element '{el_name}' is not in model_profile.yml."))
            if count < 1:
                issues.append(ValidationIssue("error", f"Element '{el_name}' count must be >= 1."))
            total_el_count += count

        uuid_val = product.get("uuid")
        if uuid_val is not None:
            s = str(uuid_val).replace("-", "")
            if not re.fullmatch(r"[0-9a-fA-F]{32}", s):
                issues.append(ValidationIssue("error", "UUID must be 32 hex characters."))

        pins = self.get_gpio_pins(product)
        seen_phys: Dict[int, str] = {}
        seen_log: Dict[int, str] = {}
        for p in pins:
            p_name = p.get("name", "unnamed")
            phys = p.get("physical_pin")
            log = p.get("logical_pin")
            mode = p.get("mode", "input")

            if phys in seen_phys:
                issues.append(ValidationIssue("error", f"Physical pin {phys} collision between '{seen_phys[phys]}' and '{p_name}'."))
            elif phys is not None:
                seen_phys[phys] = p_name

            if log in seen_log:
                issues.append(ValidationIssue("error", f"Logical pin {log} collision between '{seen_log[log]}' and '{p_name}'."))
            elif log is not None:
                seen_log[log] = p_name

            if bsp and bsp.pins and phys is not None:
                if phys not in bsp.pins:
                    issues.append(ValidationIssue("error", f"Physical pin {phys} ('{p_name}') is not valid for BSP '{bsp.name}'."))
                else:
                    caps = bsp.pins[phys].capabilities
                    if mode == "pwm_output" and "GPIO_CAP_PWM" not in caps:
                        issues.append(ValidationIssue("error", f"Pin {phys} ('{p_name}') does not support PWM."))
                    if "interrupt" in p and "GPIO_CAP_INTERRUPT" not in caps:
                        issues.append(ValidationIssue("error", f"Pin {phys} ('{p_name}') does not support interrupts."))

        for b in self.get_io_bindings(product):
            el_id = b.get("element_id", -1)
            log_pin = b.get("logical_pin", -1)
            if el_id < 0 or el_id >= total_el_count:
                issues.append(ValidationIssue("error", f"IO binding references out-of-range element_id {el_id} (active elements: 0..{max(0, total_el_count - 1)})."))
            if log_pin not in seen_log:
                issues.append(ValidationIssue("error", f"IO binding references undefined logical_pin {log_pin}."))

        return issues
