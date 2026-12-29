"""Curated Kconfig manifest loader and in-place sdkconfig / prj.conf editor."""

from dataclasses import dataclass
from pathlib import Path
import re
from typing import Any, Dict, List, Optional
import yaml


@dataclass
class KconfigItem:
    """Single curated OEM Kconfig toggle or integer setting."""

    id: str
    label: str
    description: str
    kind: str  # "bool" or "int"
    default: Any
    esp_symbol: Optional[str]
    zephyr_symbol: Optional[str]
    category: str

    def symbol_for(self, host: str) -> Optional[str]:
        return self.zephyr_symbol if host == "zephyr" else self.esp_symbol


def load_curated_manifest(path: Path) -> List[KconfigItem]:
    """Load curated Kconfig definitions from tools/scripts/kconfig_curated.yml."""
    if not path.exists():
        return []
    with open(path, "r", encoding="utf-8") as f:
        data = yaml.safe_load(f) or {}

    items: List[KconfigItem] = []
    for cat in data.get("categories", []) or []:
        cat_name = cat.get("name", "General")
        for entry in cat.get("items", []) or []:
            items.append(
                KconfigItem(
                    id=entry["id"],
                    label=entry["label"],
                    description=entry.get("description", ""),
                    kind=entry.get("type", "bool"),
                    default=entry.get("default"),
                    esp_symbol=entry.get("esp"),
                    zephyr_symbol=entry.get("zephyr"),
                    category=cat_name,
                )
            )
    return items


class KconfigStore:
    """Reads and updates sdkconfig (ESP-IDF) or prj.conf (Zephyr) in-place."""

    def __init__(self, path: Path, host: str, lines: Optional[List[str]] = None) -> None:
        self.path = path
        self.host = host
        self.lines: List[str] = lines if lines is not None else []
        self.dirty = False

    @classmethod
    def target_file_for_host(cls, repo_root: Path, host: str) -> Path:
        return repo_root / ("prj.conf" if host == "zephyr" else "sdkconfig")

    @classmethod
    def load(cls, path: Path, host: str) -> "KconfigStore":
        if not path.exists():
            return cls(path, host, [])
        text = path.read_text(encoding="utf-8", errors="ignore")
        return cls(path, host, text.splitlines())

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        content = "\n".join(self.lines) + ("\n" if self.lines else "")
        self.path.write_text(content, encoding="utf-8")
        self.dirty = False

    def get_value(self, symbol: str, kind: str, default: Any = None) -> Any:
        set_pat = re.compile(rf"^{re.escape(symbol)}=(.*)$")
        unset_pat = re.compile(rf"^#\s*{re.escape(symbol)}\s+is\s+not\s+set\s*$")
        for line in self.lines:
            s = line.strip()
            m = set_pat.match(s)
            if m:
                raw = m.group(1).strip()
                if kind == "bool":
                    return raw.lower() == "y"
                try:
                    return int(raw, 0)
                except ValueError:
                    return default
            if unset_pat.match(s) and kind == "bool":
                return False
        return default

    def set_value(self, symbol: str, kind: str, value: Any) -> None:
        if kind == "bool":
            if bool(value):
                new_line = f"{symbol}=y"
            else:
                new_line = f"{symbol}=n" if self.host == "zephyr" else f"# {symbol} is not set"
        else:
            new_line = f"{symbol}={int(value)}"

        set_pat = re.compile(rf"^{re.escape(symbol)}=")
        unset_pat = re.compile(rf"^#\s*{re.escape(symbol)}\s+is\s+not\s+set\s*$")
        commented_pat = re.compile(rf"^#\s*{re.escape(symbol)}=")

        for idx, line in enumerate(self.lines):
            s = line.strip()
            if set_pat.match(s) or unset_pat.match(s) or commented_pat.match(s):
                if self.lines[idx] != new_line:
                    self.lines[idx] = new_line
                    self.dirty = True
                return

        self.lines.append(new_line)
        self.dirty = True
