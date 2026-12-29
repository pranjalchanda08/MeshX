"""GPIO Pins and Per-Element IO Bindings tab widget."""

from typing import Any, Callable, Dict, List, Optional
from textual.app import ComposeResult
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.widgets import Button, DataTable, Label

from ..discovery import BspInfo
from ..profile_store import ProfileStore
from .modals import BindingEditorModal, PinEditorModal

PINS_TABLE_ID = "#gpio-pins-table"
BINDINGS_TABLE_ID = "#io-bindings-table"


class GpioTab(VerticalScroll):
    """Edits gpio.pins and per-element gpio.bindings for the selected product."""

    def __init__(self, on_change: Callable[[], None]) -> None:
        super().__init__()
        self.on_change = on_change
        self.store: Optional[ProfileStore] = None
        self.product: Optional[Dict[str, Any]] = None
        self.bsp: Optional[BspInfo] = None

    def compose(self) -> ComposeResult:
        yield Label("", id="gpio-validation-banner", classes="hint-text")
        with Vertical(classes="card"):
            yield Label("GPIO Hardware Pins (gpio.pins)", classes="section-title")
            yield DataTable(id="gpio-pins-table", cursor_type="row", zebra_stripes=True)
            with Horizontal(classes="btn-row"):
                yield Button("+ Add Pin", id="pin-add", variant="primary")
                yield Button("Edit Pin", id="pin-edit")
                yield Button("- Remove Pin", id="pin-del", variant="error")

        with Vertical(classes="card"):
            yield Label("Per-Element IO Bindings (gpio.bindings)", classes="section-title")
            yield DataTable(id="io-bindings-table", cursor_type="row", zebra_stripes=True)
            with Horizontal(classes="btn-row"):
                yield Button("+ Add Binding", id="bind-add", variant="primary")
                yield Button("Edit Binding", id="bind-edit")
                yield Button("- Remove Binding", id="bind-del", variant="error")

    def on_mount(self) -> None:
        self.query_one(PINS_TABLE_ID, DataTable).add_columns(
            "Logical", "Physical", "Name", "Mode", "Pull", "BSP Capabilities"
        )
        self.query_one(BINDINGS_TABLE_ID, DataTable).add_columns(
            "Element ID", "Element", "Logical Pin", "Pin Name", "Usage"
        )

    def load_product(self, store: ProfileStore, product: Optional[Dict[str, Any]], bsp: Optional[BspInfo]) -> None:
        self.store = store
        self.product = product
        self.bsp = bsp
        self.refresh_tables()

    def _element_instances(self) -> List[tuple[int, str]]:
        if not self.store or not self.product:
            return []
        instances: List[tuple[int, str]] = []
        idx = 0
        for el_name, count in self.store.get_elements(self.product):
            for sub in range(count):
                instances.append((idx, f"{el_name}[{sub}]"))
                idx += 1
        return instances

    def refresh_tables(self) -> None:
        pins_table = self.query_one(PINS_TABLE_ID, DataTable)
        bind_table = self.query_one(BINDINGS_TABLE_ID, DataTable)
        pins_table.clear()
        bind_table.clear()
        if not self.store or not self.product:
            return

        pins = self.store.get_gpio_pins(self.product)
        pin_by_log = {p.get("logical_pin"): p.get("name", "?") for p in pins}
        for idx, p in enumerate(pins):
            phys = p.get("physical_pin", "")
            caps_str = "-"
            if self.bsp and phys in self.bsp.pins:
                caps_str = ", ".join(c.replace("GPIO_CAP_", "") for c in self.bsp.pins[phys].capabilities)
            pins_table.add_row(
                str(p.get("logical_pin", "")),
                str(phys),
                str(p.get("name", "")),
                str(p.get("mode", "")),
                str(p.get("pull", "none")),
                caps_str,
                key=str(idx),
            )

        el_map = dict(self._element_instances())
        for idx, b in enumerate(self.store.get_io_bindings(self.product)):
            el_id = b.get("element_id", 0)
            log_pin = b.get("logical_pin", 0)
            bind_table.add_row(
                str(el_id),
                el_map.get(el_id, "<orphaned>"),
                str(log_pin),
                pin_by_log.get(log_pin, "<undefined>"),
                str(b.get("usage", 0)),
                key=str(idx),
            )
        self._update_banner(pins)

    def _update_banner(self, pins: List[Dict[str, Any]]) -> None:
        banner = self.query_one("#gpio-validation-banner", Label)
        if not self.store or not self.product:
            banner.update("")
            return
        issues = self.store.validate_product(self.product, [], self.bsp)
        gpio_issues = [i for i in issues if "pin" in i.message.lower() or "binding" in i.message.lower()]
        if gpio_issues:
            banner.update(f"Issue: {gpio_issues[0].message}")
        elif not pins:
            banner.update("No GPIO pins configured yet. Add pins below, then bind them to element IDs.")
        else:
            banner.update(f"{len(pins)} pin(s) configured — all GPIO pins & bindings look valid.")

    def _save_pins(self, pins: List[Dict[str, Any]]) -> None:
        if self.store and self.product is not None:
            self.store.set_gpio_pins(self.product, pins)
            self.refresh_tables()
            self.on_change()

    def _save_bindings(self, bindings: List[Dict[str, Any]]) -> None:
        if self.store and self.product is not None:
            self.store.set_io_bindings(self.product, bindings)
            self.refresh_tables()
            self.on_change()

    def _handle_pin_action(self, bid: str, pins: List[Dict[str, Any]]) -> None:
        bsp_pins = self.bsp.pins if self.bsp else {}
        if bid == "pin-add":
            next_log = max((p.get("logical_pin", -1) for p in pins), default=-1) + 1
            self.app.push_screen(
                PinEditorModal(bsp_pins, next_logical=next_log),
                lambda res: self._save_pins([*pins, res]) if res else None,
            )
            return

        row = self.query_one(PINS_TABLE_ID, DataTable).cursor_row
        if not (0 <= row < len(pins)):
            self.app.notify("Select a GPIO pin row first", severity="warning")
            return
        if bid == "pin-edit":
            def _on_edit(res: Optional[Dict[str, Any]]) -> None:
                if res:
                    pins[row] = res
                    self._save_pins(pins)
            self.app.push_screen(PinEditorModal(bsp_pins, existing=pins[row]), _on_edit)
        elif bid == "pin-del":
            pins.pop(row)
            self._save_pins(pins)

    def _handle_binding_action(self, bid: str, pins: List[Dict[str, Any]], bindings: List[Dict[str, Any]]) -> None:
        instances = self._element_instances()
        if bid == "bind-add":
            if not pins:
                self.app.notify("Add at least one GPIO pin before creating an IO binding", severity="warning")
                return
            self.app.push_screen(
                BindingEditorModal(instances, pins),
                lambda res: self._save_bindings([*bindings, res]) if res else None,
            )
            return

        row = self.query_one(BINDINGS_TABLE_ID, DataTable).cursor_row
        if not (0 <= row < len(bindings)):
            self.app.notify("Select a binding row first", severity="warning")
            return
        if bid == "bind-edit":
            def _on_edit(res: Optional[Dict[str, Any]]) -> None:
                if res:
                    bindings[row] = res
                    self._save_bindings(bindings)
            self.app.push_screen(BindingEditorModal(instances, pins, existing=bindings[row]), _on_edit)
        elif bid == "bind-del":
            bindings.pop(row)
            self._save_bindings(bindings)

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if not self.store or not self.product or not event.button.id:
            return
        bid = event.button.id
        pins = self.store.get_gpio_pins(self.product)
        if bid.startswith("pin-"):
            self._handle_pin_action(bid, pins)
        elif bid.startswith("bind-"):
            self._handle_binding_action(bid, pins, self.store.get_io_bindings(self.product))
