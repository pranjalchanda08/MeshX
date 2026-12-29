"""Modal dialogs for product, element, GPIO pin, and IO binding editing."""

from typing import Any, Dict, List, Optional
from textual.app import ComposeResult
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.screen import ModalScreen
from textual.widgets import Button, Checkbox, Input, Label, Select

from ..discovery import PinCapability
from ..profile_store import VALID_DRIVES, VALID_GPIO_MODES, VALID_PULLS, VALID_TRIGGERS


class NewProductModal(ModalScreen[Optional[tuple[str, int, Optional[str]]]]):
    """Modal to create or clone a product in prod_profile.yml."""

    def __init__(self, existing_products: List[str], default_clone: Optional[str] = None) -> None:
        super().__init__()
        self.existing_products = existing_products
        self.default_clone = default_clone

    def compose(self) -> ComposeResult:
        clone_opts = [("None (blank)", "__none__")] + [(p, p) for p in self.existing_products]
        initial_clone = self.default_clone if self.default_clone in self.existing_products else "__none__"
        with Vertical(classes="modal-box"):
            yield Label("Create / Clone Product", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Product Name:")
                yield Input(placeholder="e.g. oem_4_relay", id="np-name")
            with Horizontal(classes="field-row"):
                yield Label("PID (hex/int):")
                yield Input(value="0x0010", id="np-pid")
            with Horizontal(classes="field-row"):
                yield Label("Clone From:")
                yield Select(clone_opts, value=initial_clone, id="np-clone")
            with Horizontal(classes="btn-row"):
                yield Button("Create", variant="primary", id="np-ok")
                yield Button("Cancel", id="np-cancel")

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "np-cancel":
            self.dismiss(None)
            return
        name = self.query_one("#np-name", Input).value.strip()
        pid_raw = self.query_one("#np-pid", Input).value.strip()
        clone_val = self.query_one("#np-clone", Select).value
        if not name:
            return
        try:
            pid = int(pid_raw, 0)
        except ValueError:
            return
        clone_from = None if clone_val in (None, "__none__", Select.BLANK) else str(clone_val)
        self.dismiss((name, pid, clone_from))


class AddElementModal(ModalScreen[Optional[tuple[str, int]]]):
    """Modal to add an element from model_profile.yml."""

    def __init__(self, available_elements: List[str]) -> None:
        super().__init__()
        self.available_elements = available_elements

    def compose(self) -> ComposeResult:
        opts = [(e, e) for e in self.available_elements] or [("relay_server", "relay_server")]
        with Vertical(classes="modal-box"):
            yield Label("Add BLE Mesh Element", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Element Type:")
                yield Select(opts, value=opts[0][1], id="ae-type")
            with Horizontal(classes="field-row"):
                yield Label("Count:")
                yield Select([(str(i), str(i)) for i in range(1, 11)], value="1", id="ae-count")
            with Horizontal(classes="btn-row"):
                yield Button("Add", variant="primary", id="ae-ok")
                yield Button("Cancel", id="ae-cancel")

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "ae-cancel":
            self.dismiss(None)
            return
        el_type = self.query_one("#ae-type", Select).value
        count_val = self.query_one("#ae-count", Select).value
        if not el_type or el_type == Select.BLANK or count_val == Select.BLANK:
            return
        self.dismiss((str(el_type), int(str(count_val))))


class PinEditorModal(ModalScreen[Optional[Dict[str, Any]]]):
    """Modal to add or edit a GPIO pin entry."""

    def __init__(
        self,
        bsp_pins: Dict[int, PinCapability],
        existing: Optional[Dict[str, Any]] = None,
        next_logical: int = 0,
    ) -> None:
        super().__init__()
        self.bsp_pins = bsp_pins
        self.existing = existing or {}
        self.next_logical = next_logical

    def compose(self) -> ComposeResult:
        pin = self.existing
        phys_default = str(pin.get("physical_pin", next(iter(self.bsp_pins), 0)))
        mode_default = pin.get("mode", "output")
        pull_default = pin.get("pull", "none")
        drive_default = pin.get("drive_strength", "medium")
        pwm = pin.get("pwm", {})
        intr = pin.get("interrupt", {})

        with VerticalScroll(classes="modal-box"):
            yield Label("GPIO Pin Configuration", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Pin Name:")
                yield Input(value=str(pin.get("name", f"PIN_{self.next_logical}")), id="pe-name")
            with Horizontal(classes="field-row"):
                yield Label("Logical Pin:")
                yield Input(value=str(pin.get("logical_pin", self.next_logical)), id="pe-logical")
            with Horizontal(classes="field-row"):
                yield Label("Physical Pin:")
                if self.bsp_pins:
                    opts = [
                        (f"GPIO{p} ({cap.label}: {','.join(c.replace('GPIO_CAP_', '') for c in cap.capabilities[:4])})", str(p))
                        for p, cap in sorted(self.bsp_pins.items())
                    ]
                    val = phys_default if int(phys_default) in self.bsp_pins else opts[0][1]
                    yield Select(opts, value=val, id="pe-phys-select")
                else:
                    yield Input(value=phys_default, id="pe-phys-input")
            with Horizontal(classes="field-row"):
                yield Label("Mode:")
                yield Select([(m, m) for m in VALID_GPIO_MODES], value=mode_default, id="pe-mode")
            with Horizontal(classes="field-row"):
                yield Label("Pull:")
                yield Select([(p, p) for p in VALID_PULLS], value=pull_default, id="pe-pull")
            with Horizontal(classes="field-row"):
                yield Label("Drive:")
                yield Select([(d, d) for d in VALID_DRIVES], value=drive_default, id="pe-drive")
            with Horizontal(classes="field-row"):
                yield Label("Init Level:")
                yield Input(value=str(pin.get("initial_level", 0)), id="pe-init")
            yield Checkbox("Signal Inversion", value=bool(pin.get("signal_inversion", False)), id="pe-inv")
            yield Label("PWM (used if mode=pwm_output)", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Freq / Duty:")
                yield Input(value=str(pwm.get("frequency", 1000)), id="pe-pwm-freq")
                yield Input(value=str(pwm.get("duty_cycle", 50)), id="pe-pwm-duty")
            yield Label("Interrupt (optional)", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Trigger:")
                yield Select(
                    [(t, t) for t in VALID_TRIGGERS],
                    value=intr.get("trigger", "disabled"),
                    id="pe-intr-trig",
                )
            with Horizontal(classes="btn-row"):
                yield Button("Save Pin", variant="primary", id="pe-ok")
                yield Button("Cancel", id="pe-cancel")

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "pe-cancel":
            self.dismiss(None)
            return
        try:
            name = self.query_one("#pe-name", Input).value.strip()
            logical_pin = int(self.query_one("#pe-logical", Input).value.strip(), 0)
            if self.bsp_pins:
                phys_pin = int(str(self.query_one("#pe-phys-select", Select).value), 0)
            else:
                phys_pin = int(self.query_one("#pe-phys-input", Input).value.strip(), 0)
            mode = str(self.query_one("#pe-mode", Select).value)
            pull = str(self.query_one("#pe-pull", Select).value)
            drive = str(self.query_one("#pe-drive", Select).value)
            init_level = int(self.query_one("#pe-init", Input).value.strip(), 0)
            inv = self.query_one("#pe-inv", Checkbox).value
            pwm_freq = int(self.query_one("#pe-pwm-freq", Input).value.strip(), 0)
            pwm_duty = int(self.query_one("#pe-pwm-duty", Input).value.strip(), 0)
            intr_trig = str(self.query_one("#pe-intr-trig", Select).value)
        except ValueError:
            return

        if not name:
            return
        result: Dict[str, Any] = {
            "name": name,
            "logical_pin": logical_pin,
            "physical_pin": phys_pin,
            "mode": mode,
            "pull": pull,
            "drive_strength": drive,
            "initial_level": init_level,
            "signal_inversion": inv,
        }
        if mode == "pwm_output":
            result["pwm"] = {"frequency": pwm_freq, "resolution": 10, "duty_cycle": pwm_duty, "channel": 0}
        if intr_trig != "disabled":
            result["interrupt"] = {"trigger": intr_trig, "task_priority": 5, "task_stack_size": 2048}
        self.dismiss(result)


class BindingEditorModal(ModalScreen[Optional[Dict[str, Any]]]):
    """Modal to add or edit a per-element IO binding (gpio.bindings)."""

    def __init__(
        self,
        element_instances: List[tuple[int, str]],
        pins: List[Dict[str, Any]],
        existing: Optional[Dict[str, Any]] = None,
    ) -> None:
        super().__init__()
        self.element_instances = element_instances
        self.pins = pins
        self.existing = existing or {}

    def compose(self) -> ComposeResult:
        el_opts = [(f"{idx}: {label}", str(idx)) for idx, label in self.element_instances] or [("0: element_0", "0")]
        pin_opts = [(f"{p['logical_pin']}: {p.get('name', 'PIN')}", str(p["logical_pin"])) for p in self.pins] or [("0: PIN_0", "0")]
        el_def = str(self.existing.get("element_id", el_opts[0][1]))
        pin_def = str(self.existing.get("logical_pin", pin_opts[0][1]))
        usage_def = str(self.existing.get("usage", 1))

        with Vertical(classes="modal-box"):
            yield Label("Per-Element IO Binding", classes="section-title")
            with Horizontal(classes="field-row"):
                yield Label("Element:")
                yield Select(el_opts, value=el_def if any(v == el_def for _, v in el_opts) else el_opts[0][1], id="be-el")
            with Horizontal(classes="field-row"):
                yield Label("Logical Pin:")
                yield Select(pin_opts, value=pin_def if any(v == pin_def for _, v in pin_opts) else pin_opts[0][1], id="be-pin")
            with Horizontal(classes="field-row"):
                yield Label("Usage ID:")
                yield Input(value=usage_def, id="be-usage")
            with Horizontal(classes="btn-row"):
                yield Button("Save Binding", variant="primary", id="be-ok")
                yield Button("Cancel", id="be-cancel")

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "be-cancel":
            self.dismiss(None)
            return
        try:
            el_id = int(str(self.query_one("#be-el", Select).value), 0)
            log_pin = int(str(self.query_one("#be-pin", Select).value), 0)
            usage = int(self.query_one("#be-usage", Input).value.strip(), 0)
        except ValueError:
            return
        self.dismiss({"element_id": el_id, "logical_pin": log_pin, "usage": usage})
