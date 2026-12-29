from pathlib import Path
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

import meshx


def test_meshx_cli_uses_tui_only_and_preserves_config():
    meshx._init_bsp_and_plat_lists()
    parser = meshx._create_arg_parser()

    tui_args = parser.parse_args(["--tui"])
    assert tui_args.tui is True
    assert tui_args.config is False

    cfg_args = parser.parse_args(["-C"])
    assert cfg_args.config is True
    assert cfg_args.tui is False
