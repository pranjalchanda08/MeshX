"""Product & Elements tab widget."""

from typing import Any, Callable, Dict, List, Optional
from textual.app import ComposeResult
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.widgets import Button, Checkbox, DataTable, Input, Label, Select

from ..profile_store import KNOWN_COMPONENTS, KNOWN_TEST_FLAGS, ProfileStore
from .modals import AddElementModal

ELEMENTS_TABLE_ID = "#elements-table"
ELEMENT_COUNT_SELECT_ID = "#el-count-select"


class ProductTab(VerticalScroll):
    """Edits product metadata, element composition, components, and test flags."""

    def __init__(self, on_change: Callable[[], None], available_elements: List[str]) -> None:
        super().__init__()
        self.on_change = on_change
        self.available_elements = available_elements
        self.store: Optional[ProfileStore] = None
        self.product: Optional[Dict[str, Any]] = None

    def compose(self) -> ComposeResult:
        with Vertical(classes="card"):
            yield Label("Product Identity", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Company ID:")
                yield Input(id="prod-cid", placeholder="0x7908")
                yield Label("Product ID:")
                yield Input(id="prod-pid", placeholder="0x0001")
            with Horizontal(classes="field-row"):
                yield Label("Device UUID:")
                yield Input(id="prod-uuid", placeholder="32-char hex (optional)")
                yield Label("Mgmt UUID:")
                yield Input(id="prod-mgmt-uuid", placeholder="32-char hex (optional)")

        with Vertical(classes="card"):
            yield Label("BLE Mesh Elements", classes="section-title")
            yield DataTable(id="elements-table", cursor_type="row", zebra_stripes=True)
            yield Label("No elements configured.", id="elements-summary", classes="hint-text")
            with Horizontal(classes="btn-row"):
                yield Button("+ Add Element", id="el-add", variant="primary")
                yield Label("Count:", classes="inline-label")
                yield Select([(str(i), str(i)) for i in range(1, 11)], value="1", id="el-count-select")
                yield Button("- Remove", id="el-del", variant="error")

        with Vertical(classes="card"):
            yield Label("Components & Test Flags", classes="section-title")
            with Horizontal(classes="flags-row"):
                yield Label("Components:")
                for comp in KNOWN_COMPONENTS:
                    yield Checkbox(comp, id=f"comp-{comp}")
            with Horizontal(classes="flags-row"):
                yield Label("Test Flags:")
                for flag in KNOWN_TEST_FLAGS:
                    yield Checkbox(flag, id=f"test-{flag}")

    def on_mount(self) -> None:
        self.query_one(ELEMENTS_TABLE_ID, DataTable).add_columns("#", "Element Type", "Count")

    def load_product(self, store: ProfileStore, product: Optional[Dict[str, Any]]) -> None:
        self.store = store
        self.product = product
        with self.prevent(Input.Changed, Select.Changed, Checkbox.Changed):
            self.query_one("#prod-cid", Input).value = f"0x{store.cid:04x}"
            self.query_one("#prod-mgmt-uuid", Input).value = store.mgmt_uuid
            if product is None:
                self.query_one("#prod-pid", Input).value = ""
                self.query_one("#prod-uuid", Input).value = ""
                self._refresh_elements([])
            else:
                pid = product.get("pid", 0)
                self.query_one("#prod-pid", Input).value = f"0x{pid:04x}" if isinstance(pid, int) else str(pid)
                self.query_one("#prod-uuid", Input).value = str(product.get("uuid", "") or "")
                self._refresh_elements(store.get_elements(product))
                self._load_flags(store, product)

    def _load_flags(self, store: ProfileStore, product: Dict[str, Any]) -> None:
        comps = store.get_components(product)
        for comp in KNOWN_COMPONENTS:
            self.query_one(f"#comp-{comp}", Checkbox).value = comps.get(comp, False)
        tests = store.get_test_flags(product)
        for flag in KNOWN_TEST_FLAGS:
            self.query_one(f"#test-{flag}", Checkbox).value = tests.get(flag, False)

    def _refresh_elements(self, elements: List[tuple[str, int]]) -> None:
        table = self.query_one(ELEMENTS_TABLE_ID, DataTable)
        prev_row = table.cursor_row
        table.clear()
        total = 0
        for idx, (name, count) in enumerate(elements):
            table.add_row(str(idx), name, str(count), key=str(idx))
            total += count

        summary = self.query_one("#elements-summary", Label)
        if total > 0:
            summary.update(f"Active element instances: {total} (IDs 0..{total - 1}) — map pins in Tab 2")
        else:
            summary.update("No elements configured. Click '+ Add Element' to add one.")

        if elements:
            target_row = min(max(0, prev_row), len(elements) - 1)
            table.move_cursor(row=target_row)
            self._sync_count_select(elements[target_row][1])

    def _sync_count_select(self, count: int) -> None:
        sel = self.query_one(ELEMENT_COUNT_SELECT_ID, Select)
        clamped = str(min(max(1, count), 10))
        if sel.value != clamped:
            with sel.prevent(Select.Changed):
                sel.value = clamped

    def on_data_table_row_highlighted(self, event: DataTable.RowHighlighted) -> None:
        if self.store is None or self.product is None:
            return
        if event.data_table.id != "elements-table":
            return
        elements = self.store.get_elements(self.product)
        if 0 <= event.cursor_row < len(elements):
            self._sync_count_select(elements[event.cursor_row][1])

    def on_select_changed(self, event: Select.Changed) -> None:
        if self.store is None or self.product is None:
            return
        if event.select.id != "el-count-select" or event.value == Select.BLANK:
            return
        row_idx = self.query_one(ELEMENTS_TABLE_ID, DataTable).cursor_row
        elements = self.store.get_elements(self.product)
        if 0 <= row_idx < len(elements):
            name, _ = elements[row_idx]
            elements[row_idx] = (name, int(str(event.value)))
            self._save_elements(elements)

    def _save_elements(self, elements: List[tuple[str, int]]) -> None:
        if self.store and self.product is not None:
            self.store.set_elements(self.product, elements)
            self._refresh_elements(elements)
            self.on_change()

    def on_input_changed(self, event: Input.Changed) -> None:
        if self.store is None:
            return
        iid = event.input.id
        if iid == "prod-cid":
            self._try_set_int(lambda v: setattr(self.store, "cid", v), event.value)
        elif iid == "prod-mgmt-uuid":
            self.store.mgmt_uuid = event.value
            self.on_change()
        elif self.product is not None and iid == "prod-pid":
            self._try_set_int(self._set_product_pid, event.value)
        elif self.product is not None and iid == "prod-uuid":
            val = event.value.strip()
            if val:
                self.product["uuid"] = val
            else:
                self.product.pop("uuid", None)
            self.store.dirty = True
            self.on_change()

    def _try_set_int(self, setter: Callable[[int], None], raw: str) -> None:
        try:
            setter(int(raw.strip(), 0))
            self.on_change()
        except ValueError:
            pass

    def _set_product_pid(self, value: int) -> None:
        if self.product is not None and self.store is not None:
            self.product["pid"] = value
            self.store.dirty = True

    def on_checkbox_changed(self, event: Checkbox.Changed) -> None:
        if self.store is None or self.product is None:
            return
        cid = event.checkbox.id or ""
        if cid.startswith("comp-"):
            flags = {c: self.query_one(f"#comp-{c}", Checkbox).value for c in KNOWN_COMPONENTS}
            self.store.set_components(self.product, flags)
            self.on_change()
        elif cid.startswith("test-"):
            flags = {t: self.query_one(f"#test-{t}", Checkbox).value for t in KNOWN_TEST_FLAGS}
            self.store.set_test_flags(self.product, flags)
            self.on_change()

    def _on_element_added(self, res: Optional[tuple[str, int]]) -> None:
        if not res or not self.store or self.product is None:
            return
        elements = self.store.get_elements(self.product)
        el_name, cnt = res
        for i, (n, c) in enumerate(elements):
            if n == el_name:
                elements[i] = (n, c + cnt)
                self._save_elements(elements)
                return
        elements.append((el_name, cnt))
        self._save_elements(elements)

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if self.store is None or self.product is None:
            return
        bid = event.button.id
        if bid == "el-add":
            self.app.push_screen(AddElementModal(self.available_elements), self._on_element_added)
            return

        table = self.query_one(ELEMENTS_TABLE_ID, DataTable)
        row_idx = table.cursor_row
        elements = self.store.get_elements(self.product)
        if not (0 <= row_idx < len(elements)):
            self.app.notify("Select an element row first", severity="warning")
            return

        if bid == "el-del":
            elements.pop(row_idx)
            self._save_elements(elements)
