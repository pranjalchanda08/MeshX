"""Live build/flash/validation logs tab widget with O(1) append & copy support."""

from textual.app import ComposeResult
from textual.containers import Horizontal, Vertical
from textual.widgets import Button, TextArea


class LogsTab(Vertical):
    """Streaming, selectable log output for code_gen validation and meshx.py actions."""

    def compose(self) -> ComposeResult:
        with Horizontal(classes="btn-row"):
            yield Button("Copy All", id="logs-copy")
            yield Button("Clear Logs", id="logs-clear")
        yield TextArea("", id="logs-view", read_only=True, show_line_numbers=False)

    def append_line(self, line: str) -> None:
        view = self.query_one("#logs-view", TextArea)
        view.insert(f"{line}\n", view.document.end)
        view.scroll_end(animate=False)

    def clear(self) -> None:
        self.query_one("#logs-view", TextArea).clear()

    def on_button_pressed(self, event: Button.Pressed) -> None:
        if event.button.id == "logs-clear":
            self.clear()
        elif event.button.id == "logs-copy":
            view = self.query_one("#logs-view", TextArea)
            text = view.selected_text or view.text
            if text:
                copy_fn = getattr(self.app, "copy_text_to_clipboard", None)
                if callable(copy_fn):
                    copy_fn(text)
                else:
                    self.app.copy_to_clipboard(text)
                self.app.notify("Logs copied to clipboard")
