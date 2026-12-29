from pathlib import Path
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "tools" / "scripts"))

from tui.discovery import discover_bsps, discover_elements
from tui.profile_store import ProfileStore


def test_add_clone_delete_product_and_roundtrip(tmp_path):
    profile_path = tmp_path / "prod_profile.yml"
    store = ProfileStore.load(profile_path)
    prod = store.add_product("oem_relay", 0x0042)
    assert prod["pid"] == 0x0042
    store.set_elements(prod, [("relay_server", 2), ("sensor_server", 1)])
    store.set_gpio_pins(
        prod,
        [
            {"name": "R1", "logical_pin": 0, "physical_pin": 4, "mode": "output"},
            {"name": "R2", "logical_pin": 1, "physical_pin": 5, "mode": "output"},
        ],
    )
    store.set_io_bindings(
        prod,
        [{"element_id": 0, "logical_pin": 0, "usage": 1}, {"element_id": 1, "logical_pin": 1, "usage": 1}],
    )
    store.save()

    reloaded = ProfileStore.load(profile_path)
    assert reloaded.list_products() == ["oem_relay"]
    reloaded_prod = reloaded.get_product("oem_relay")
    assert reloaded.get_elements(reloaded_prod) == [("relay_server", 2), ("sensor_server", 1)]
    assert len(reloaded.get_io_bindings(reloaded_prod)) == 2

    reloaded.add_product("oem_relay_v2", 0x0043, clone_from="oem_relay")
    assert reloaded.delete_product("oem_relay") is True
    assert reloaded.list_products() == ["oem_relay_v2"]


def test_validate_catches_pin_collision_and_orphaned_binding():
    bsps = discover_bsps(REPO_ROOT)
    elements = discover_elements(REPO_ROOT)
    store = ProfileStore(Path("dummy.yml"))
    prod = store.add_product("bad_prod", 0x0010)
    store.set_elements(prod, [("relay_server", 1)])
    store.set_gpio_pins(
        prod,
        [
            {"name": "A", "logical_pin": 0, "physical_pin": 4, "mode": "output"},
            {"name": "B", "logical_pin": 0, "physical_pin": 4, "mode": "output"},
        ],
    )
    store.set_io_bindings(prod, [{"element_id": 3, "logical_pin": 99, "usage": 1}])

    issues = store.validate_product(prod, elements, bsps["xiao_c3"])
    msgs = "\n".join(i.message for i in issues)
    assert "Physical pin 4 collision" in msgs
    assert "Logical pin 0 collision" in msgs
    assert "out-of-range element_id 3" in msgs
    assert "undefined logical_pin 99" in msgs
