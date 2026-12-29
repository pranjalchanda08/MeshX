"""Main Textual application for MeshX OEM Product & BSP Configurator."""

import asyncio
from pathlib import Path
import shutil
import subprocess
import sys
from typing import Dict, List, Optional

from textual.app import App, ComposeResult
from textual.binding import Binding
from textual.containers import Horizontal, Vertical
from textual.widgets import Button, Footer, Header, Input, Label, Select, TabbedContent, TabPane, TextArea

from .discovery import BspInfo, discover_bsps, discover_elements, discover_serial_ports
from .kconfig_store import KconfigStore, load_curated_manifest
from .profile_store import ProfileStore
from .runner import build_meshx_command, check_host_environment, stream_command, validate_codegen_dry_run
from .screens.gpio_tab import GpioTab
from .screens.kconfig_tab import KconfigTab
from .screens.logs_tab import LogsTab
from .screens.modals import NewProductModal
from .screens.product_tab import ProductTab


class MeshXConfigApp(App):
    """Single-point OEM Configurator & Launcher for MeshX."""

    TITLE = "MeshX OEM Product & BSP Configurator"
    CSS_PATH = "app.tcss"
    BINDINGS = [
        Binding("ctrl+s", "save_all", "Save"),
        Binding("ctrl+b", "run_build", "Build"),
        Binding("ctrl+q", "quit", "Quit"),
        Binding("ctrl+c", "copy_or_quit", "Copy/Quit", show=False),
    ]

    def __init__(
        self,
        repo_root: Optional[Path] = None,
        initial_bsp: Optional[str] = None,
        initial_host: Optional[str] = None,
        initial_product: Optional[str] = None,
    ) -> None:
        super().__init__()
        self.repo_root = repo_root or Path(__file__).resolve().parents[3]
        self.bsps: Dict[str, BspInfo] = discover_bsps(self.repo_root)
        self.available_elements: List[str] = discover_elements(self.repo_root)
        self.kconfig_manifest = load_curated_manifest(self.repo_root / "tools" / "scripts" / "kconfig_curated.yml")

        self.current_bsp_name = initial_bsp if initial_bsp in self.bsps else next(iter(self.bsps), "")
        bsp = self.bsps.get(self.current_bsp_name)
        default_host = bsp.supported_hosts[0] if bsp and bsp.supported_hosts else "esp"
        self.current_host = initial_host or default_host
        self.current_build_type = "Debug"

        self.profile_store: Optional[ProfileStore] = None
        self.kconfig_store: Optional[KconfigStore] = None
        self.current_product_name: Optional[str] = initial_product
        self._syncing_selectors = False

    def compose(self) -> ComposeResult:
        yield Header()
        bsp_opts = [(name, name) for name in self.bsps] or [("none", "none")]
        host_opts = [("esp", "esp"), ("zephyr", "zephyr")]
        bt_opts = [("Debug", "Debug"), ("Release", "Release")]

        with Vertical(id="top-bar"):
            with Horizontal(classes="bar-row"):
                yield Label("BSP:", classes="bar-label")
                yield Select(bsp_opts, value=self.current_bsp_name or "none", id="bsp-select")
                yield Label("Host:", classes="bar-label")
                yield Select(host_opts, value=self.current_host, id="host-select")
                yield Label("Build:", classes="bar-label")
                yield Select(bt_opts, value=self.current_build_type, id="build-type-select")
                yield Label("Port:", classes="bar-label")
                yield Select([("Scanning...", "__none__")], value="__none__", id="port-select")
                yield Button("Rescan", id="port-refresh")
            with Horizontal(classes="bar-row"):
                yield Label("Product:", classes="bar-label")
                yield Select([("none", "none")], value="none", id="prod-select")
                yield Button("+ New", id="prod-new", variant="primary")
                yield Button("Clone", id="prod-clone")
                yield Button("Delete", id="prod-del", variant="error")

        with TabbedContent(id="main-tabs"):
            with TabPane("1. Product & Elements", id="tab-product"):
                yield ProductTab(self._on_config_changed, self.available_elements)
            with TabPane("2. GPIO & IO Bindings", id="tab-gpio"):
                yield GpioTab(self._on_config_changed)
            with TabPane("3. BSP Features (Kconfig)", id="tab-kconfig"):
                yield KconfigTab(self.kconfig_manifest, self._on_config_changed)
            with TabPane("4. Logs", id="tab-logs"):
                yield LogsTab()

        with Vertical(id="bottom-bar"):
            yield Label("Ready", id="status-line")
            with Horizontal(id="action-row"):
                yield Button("Save", id="act-save", variant="success")
                yield Button("Validate", id="act-validate")
                yield Button("Clean -bc", id="act-clean-build", variant="primary")
                yield Button("Build -b", id="act-build", variant="primary")
                yield Button("Flash", id="act-flash")
                yield Button("Erase", id="act-erase")
                yield Button("Monitor", id="act-monitor")
                yield Button("Menuconfig", id="act-menuconfig")
        yield Footer()

    def on_mount(self) -> None:
        self._load_bsp_and_kconfig()
        self.run_worker(self._refresh_ports_async(), exclusive=False)

    def _load_bsp_and_kconfig(self) -> None:
        bsp = self.bsps.get(self.current_bsp_name)
        if bsp:
            self.profile_store = ProfileStore.load(bsp.prod_profile_path)
            products = self.profile_store.list_products()
            if self.current_product_name not in products:
                self.current_product_name = products[0] if products else None

            self._syncing_selectors = True
            try:
                prod_select = self.query_one("#prod-select", Select)
                opts = [(p, p) for p in products] or [("No products", "__none__")]
                prod_select.set_options(opts)
                prod_select.value = self.current_product_name or "__none__"
            finally:
                self._syncing_selectors = False

        kc_path = KconfigStore.target_file_for_host(self.repo_root, self.current_host)
        self.kconfig_store = KconfigStore.load(kc_path, self.current_host)
        self.query_one(KconfigTab).load_store(self.kconfig_store, self.current_host)
        self._load_active_product()

    def _load_active_product(self) -> None:
        if not self.profile_store:
            return
        prod = self.profile_store.get_product(self.current_product_name) if self.current_product_name else None
        bsp = self.bsps.get(self.current_bsp_name)
        self.query_one(ProductTab).load_product(self.profile_store, prod)
        self.query_one(GpioTab).load_product(self.profile_store, prod, bsp)
        self._update_status()

    def _on_config_changed(self) -> None:
        self._update_status()

    def on_tabbed_content_tab_activated(self, event: TabbedContent.TabActivated) -> None:
        if event.pane.id == "tab-gpio":
            self.query_one(GpioTab).refresh_tables()

    def _update_status(self) -> None:
        dirty_parts = []
        if self.profile_store and self.profile_store.dirty:
            dirty_parts.append("prod_profile.yml")
        if self.kconfig_store and self.kconfig_store.dirty:
            dirty_parts.append(self.kconfig_store.path.name)

        issue_text = "Valid"
        if self.profile_store and self.current_product_name:
            prod = self.profile_store.get_product(self.current_product_name)
            if prod:
                issues = self.profile_store.validate_product(
                    prod, self.available_elements, self.bsps.get(self.current_bsp_name)
                )
                errors = [i for i in issues if i.severity == "error"]
                warnings = [i for i in issues if i.severity == "warning"]
                if errors:
                    issue_text = f"ERROR: {errors[0].message}"
                elif warnings:
                    issue_text = f"WARN: {warnings[0].message}"

        dirty_str = f" | Unsaved: {', '.join(dirty_parts)}" if dirty_parts else ""
        self.query_one("#status-line", Label).update(f"Status: {issue_text}{dirty_str}")

    def on_select_changed(self, event: Select.Changed) -> None:
        if self._syncing_selectors or event.value == Select.BLANK:
            return
        sid = event.select.id
        if sid == "bsp-select":
            self.current_bsp_name = str(event.value)
            self.current_product_name = None
            self._load_bsp_and_kconfig()
        elif sid == "host-select":
            self.current_host = str(event.value)
            self._load_bsp_and_kconfig()
        elif sid == "build-type-select":
            self.current_build_type = str(event.value)
        elif sid == "prod-select":
            val = str(event.value)
            self.current_product_name = None if val == "__none__" else val
            self._load_active_product()

    def copy_text_to_clipboard(self, text: str) -> None:
        """Copy text via Textual OSC 52 and native OS clipboard fallback."""
        self.copy_to_clipboard(text)
        if sys.platform == "win32":
            try:
                subprocess.run(["clip"], input=text, text=True, check=False)
            except OSError:
                pass
            return
        for tool in (["wl-copy"], ["xclip", "-selection", "clipboard"], ["xsel", "--clipboard", "--input"]):
            if shutil.which(tool[0]):
                try:
                    subprocess.run(tool, input=text, text=True, check=False)
                except OSError:
                    pass
                break

    def _get_active_selection(self) -> str:
        selected = self.screen.get_selected_text()
        if selected:
            return selected
        focused = self.focused
        if isinstance(focused, (TextArea, Input)) and focused.selected_text:
            return focused.selected_text
        return ""

    def action_copy_or_quit(self) -> None:
        selected = self._get_active_selection()
        if selected:
            self.copy_text_to_clipboard(selected)
            self.notify("Copied to clipboard")
            return
        self.exit()

    def action_save_all(self) -> None:
        saved = []
        if self.profile_store and self.profile_store.dirty:
            self.profile_store.save()
            saved.append(self.profile_store.path.name)
        if self.kconfig_store and self.kconfig_store.dirty:
            self.kconfig_store.save()
            saved.append(self.kconfig_store.path.name)
        self._update_status()
        if saved:
            self.query_one(LogsTab).append_line(f"[Saved] {', '.join(saved)}")

    def action_run_build(self) -> None:
        self.run_worker(self._execute_meshx_action("build"), exclusive=True)

    def _selected_port(self) -> Optional[str]:
        val = self.query_one("#port-select", Select).value
        if val in (None, "__none__", Select.BLANK):
            return None
        return str(val)

    async def _refresh_ports_async(self) -> None:
        port_select = self.query_one("#port-select", Select)
        current = self._selected_port()
        ports = await asyncio.to_thread(discover_serial_ports)
        opts = ports or [("No ports found", "__none__")]
        with port_select.prevent(Select.Changed):
            port_select.set_options(opts)
            valid_vals = [v for _, v in opts]
            port_select.value = current if current in valid_vals else opts[0][1]

    async def _execute_meshx_action(self, action: str) -> None:
        if not self.current_bsp_name:
            return
        port = self._selected_port()
        if action in ("flash", "erase", "monitor") and not port:
            self.notify("Select a serial port first (or click Rescan)", severity="warning")
            return
        self.action_save_all()
        logs = self.query_one(LogsTab)
        status = self.query_one("#status-line", Label)
        self.query_one("#main-tabs", TabbedContent).active = "tab-logs"
        env_err = check_host_environment(self.current_host)
        if env_err:
            logs.append_line(f"[Env Error] {env_err}")
            status.update(f"Status: {env_err}")
            return
        cmd = build_meshx_command(
            self.repo_root,
            self.current_bsp_name,
            self.current_host,
            self.current_build_type,
            self.current_product_name,
            action,
            port=port,
            decode=(action == "monitor"),
        )
        logs.append_line(f"$ {' '.join(cmd)}")
        status.update(f"Status: Running {action}...")
        try:
            rc = await stream_command(cmd, self.repo_root, logs.append_line)
            logs.append_line(f"[Exit Code: {rc}]")
            status.update(f"Status: {action} {'OK' if rc == 0 else f'FAILED (exit {rc})'}")
        except Exception as exc:
            logs.append_line(f"[Error] {exc}")
            status.update(f"Status: {action} ERROR: {exc}")

    def _open_new_product_modal(self, clone_current: bool) -> None:
        if not self.profile_store:
            return
        default_clone = self.current_product_name if clone_current else None

        def _after_new(res: Optional[tuple[str, int, Optional[str]]]) -> None:
            if res and self.profile_store:
                name, pid, clone_from = res
                try:
                    self.profile_store.add_product(name, pid, clone_from=clone_from)
                    self.current_product_name = name
                    self._load_bsp_and_kconfig()
                except ValueError as exc:
                    self.query_one(LogsTab).append_line(f"[Error] {exc}")

        self.push_screen(NewProductModal(self.profile_store.list_products(), default_clone), _after_new)

    async def _run_validate_async(self) -> None:
        self.action_save_all()
        bsp = self.bsps.get(self.current_bsp_name)
        if not (bsp and self.current_product_name):
            return
        status = self.query_one("#status-line", Label)
        status.update("Status: Running code_gen dry-run...")
        ok, out = await asyncio.to_thread(
            validate_codegen_dry_run, self.repo_root, bsp.prod_profile_path, self.current_product_name
        )
        self.query_one(LogsTab).append_line(out or ("Validation OK" if ok else "Validation failed"))
        status.update(f"Status: {'code_gen dry-run OK' if ok else 'code_gen dry-run FAILED'}")
        self.notify("code_gen dry-run OK" if ok else "code_gen dry-run FAILED", severity="information" if ok else "error")

    def _run_interactive_action(self, action: str) -> None:
        port = self._selected_port()
        if action == "monitor" and not port:
            self.notify("Select a serial port first (or click Rescan)", severity="warning")
            return
        cmd = build_meshx_command(
            self.repo_root,
            self.current_bsp_name,
            self.current_host,
            self.current_build_type,
            self.current_product_name,
            action,
            port=port,
            decode=(action == "monitor"),
        )
        with self.suspend():
            subprocess.run(cmd, cwd=str(self.repo_root), check=False)

    def on_button_pressed(self, event: Button.Pressed) -> None:
        bid = event.button.id or ""
        async_actions = {
            "act-clean-build": "clean_build",
            "act-build": "build",
            "act-flash": "flash",
            "act-erase": "erase",
        }
        if bid == "port-refresh":
            self.run_worker(self._refresh_ports_async(), exclusive=False)
        elif bid in ("prod-new", "prod-clone"):
            self._open_new_product_modal(clone_current=(bid == "prod-clone"))
        elif bid == "prod-del" and self.profile_store and self.current_product_name:
            self.profile_store.delete_product(self.current_product_name)
            self.current_product_name = None
            self._load_bsp_and_kconfig()
        elif bid == "act-save":
            self.action_save_all()
        elif bid == "act-validate":
            self.run_worker(self._run_validate_async(), exclusive=True)
        elif bid in async_actions:
            self.run_worker(self._execute_meshx_action(async_actions[bid]), exclusive=True)
        elif bid in ("act-monitor", "act-menuconfig"):
            self._run_interactive_action("monitor" if bid == "act-monitor" else "menuconfig")


def run_tui(
    repo_root: Optional[Path] = None,
    bsp: Optional[str] = None,
    host: Optional[str] = None,
    product: Optional[str] = None,
) -> None:
    """Entrypoint called by meshx.py --config."""
    app = MeshXConfigApp(repo_root=repo_root, initial_bsp=bsp, initial_host=host, initial_product=product)
    app.run()


if __name__ == "__main__":
    run_tui()
