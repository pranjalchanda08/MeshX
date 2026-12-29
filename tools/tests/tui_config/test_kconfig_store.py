from pathlib import Path
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

from tui.kconfig_store import KconfigStore, load_curated_manifest


def test_load_curated_manifest():
    items = load_curated_manifest(REPO_ROOT / "tools" / "scripts" / "kconfig_curated.yml")
    ids = [i.id for i in items]
    assert "mesh_relay" in ids
    assert "subnet_count" in ids


def test_kconfig_store_preserves_comments_and_toggles_esp_and_zephyr(tmp_path):
    sdk = tmp_path / "sdkconfig"
    sdk.write_text("# Header comment\nCONFIG_BT_MESH_RELAY=y\nCONFIG_OTHER=42\n", encoding="utf-8")
    esp_store = KconfigStore.load(sdk, "esp")
    assert esp_store.get_value("CONFIG_BT_MESH_RELAY", "bool") is True
    esp_store.set_value("CONFIG_BT_MESH_RELAY", "bool", False)
    esp_store.set_value("CONFIG_LOG_DEFAULT_LEVEL", "int", 3)
    esp_store.save()

    text = sdk.read_text(encoding="utf-8")
    assert "# Header comment" in text
    assert "# CONFIG_BT_MESH_RELAY is not set" in text
    assert "CONFIG_OTHER=42" in text
    assert "CONFIG_LOG_DEFAULT_LEVEL=3" in text

    prj = tmp_path / "prj.conf"
    prj.write_text("# Zephyr config\nCONFIG_BT_MESH_FRIEND=n\n", encoding="utf-8")
    zephyr_store = KconfigStore.load(prj, "zephyr")
    assert zephyr_store.get_value("CONFIG_BT_MESH_FRIEND", "bool") is False
    zephyr_store.set_value("CONFIG_BT_MESH_FRIEND", "bool", True)
    zephyr_store.save()
    assert "CONFIG_BT_MESH_FRIEND=y" in prj.read_text(encoding="utf-8")
