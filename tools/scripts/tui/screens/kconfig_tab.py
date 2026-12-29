"""Curated Kconfig toggles tab widget."""

from typing import Callable, Dict, List, Optional
from textual.app import ComposeResult
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.widgets import Input, Label, Switch

from ..kconfig_store import KconfigItem, KconfigStore


class KconfigTab(VerticalScroll):
    """Displays curated Kconfig toggles mapped to sdkconfig or prj.conf."""

    def __init__(self, manifest: List[KconfigItem], on_change: Callable[[], None]) -> None:
        super().__init__(id="kconfig-scroll")
        self.manifest = manifest
        self.on_change = on_change
        self.store: Optional[KconfigStore] = None
        self.host = "esp"
        self._item_by_id: Dict[str, KconfigItem] = {item.id: item for item in manifest}

    def compose(self) -> ComposeResult:
        yield Label("Target file: sdkconfig", id="kconfig-target-file", classes="hint-text")
        grouped: Dict[str, List[KconfigItem]] = {}
        for item in self.manifest:
            grouped.setdefault(item.category, []).append(item)

        for cat_name, items in grouped.items():
            with Vertical(classes="card"):
                yield Label(cat_name, classes="section-title")
                for item in items:
                    with Horizontal(classes="kconfig-row"):
                        yield Label(item.label, classes="kconfig-label")
                        if item.kind == "bool":
                            yield Switch(value=bool(item.default), id=f"kc-{item.id}")
                        else:
                            yield Input(value=str(item.default), id=f"kc-{item.id}", classes="kconfig-input")
                        yield Label(item.description, id=f"kcd-{item.id}", classes="kconfig-desc")

    def load_store(self, store: KconfigStore, host: str) -> None:
        self.store = store
        self.host = host
        self.query_one("#kconfig-target-file", Label).update(
            f"Editing {store.path.name} ({host.upper()} host) — press Save to write changes"
        )
        with self.prevent(Switch.Changed, Input.Changed):
            for item in self.manifest:
                sym = item.symbol_for(host)
                widget = self.query_one(f"#kc-{item.id}")
                desc_label = self.query_one(f"#kcd-{item.id}", Label)
                if sym is None:
                    widget.disabled = True
                    other = "Zephyr" if host == "esp" else "ESP-IDF"
                    desc_label.update(f"[{other}-only] {item.description}")
                    continue
                widget.disabled = False
                desc_label.update(item.description)
                val = store.get_value(sym, item.kind, item.default)
                if item.kind == "bool":
                    assert isinstance(widget, Switch)
                    widget.value = bool(val)
                else:
                    assert isinstance(widget, Input)
                    widget.value = str(val)

    def on_switch_changed(self, event: Switch.Changed) -> None:
        if self.store is None:
            return
        wid = event.switch.id or ""
        if wid.startswith("kc-"):
            item = self._item_by_id.get(wid[3:])
            if item:
                sym = item.symbol_for(self.host)
                if sym:
                    self.store.set_value(sym, "bool", event.value)
                    self.on_change()

    def on_input_changed(self, event: Input.Changed) -> None:
        if self.store is None:
            return
        wid = event.input.id or ""
        if wid.startswith("kc-"):
            item = self._item_by_id.get(wid[3:])
            if item and item.kind == "int":
                sym = item.symbol_for(self.host)
                if sym:
                    try:
                        self.store.set_value(sym, "int", int(event.value.strip(), 0))
                        self.on_change()
                    except ValueError:
                        pass
