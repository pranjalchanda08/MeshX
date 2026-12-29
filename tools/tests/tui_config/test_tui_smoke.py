import asyncio
from pathlib import Path
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

from tui.app import MeshXConfigApp
from tui.screens.logs_tab import LogsTab


def test_tui_mounts_and_loads_bsp():
    async def _run():
        app = MeshXConfigApp(repo_root=REPO_ROOT, initial_bsp="xiao_c3")
        async with app.run_test() as pilot:
            await pilot.pause()
            assert app.current_bsp_name == "xiao_c3"
            assert app.profile_store is not None
            assert len(app.profile_store.list_products()) > 0
            logs = app.query_one(LogsTab)
            logs.append_line("hello log")
            assert "hello log" in logs.query_one("#logs-view").text

    asyncio.run(_run())
