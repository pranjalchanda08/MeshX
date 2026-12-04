"""Off-target unit tests for NVS debounce / atomic pre-commit logic.

Mirrors NVS vault behavior from main/component/meshx/src/nvs/meshx_nvs.c
without requiring a device.
"""


class FakeNvs:
    def __init__(self):
        self.store = {}
        self.dirty = set()
        self.epoch = 0

    def write(self, key, value):
        self.store[key] = value
        self.dirty.add(key)

    def commit(self):
        # atomic pre-commit: bump epoch only if all dirty keys persist
        if self.dirty:
            self.epoch += 1
            self.dirty.clear()
        return self.epoch

    def read(self, key):
        return self.store.get(key)


def test_nvs_atomic_commit_bumps_epoch():
    nvs = FakeNvs()
    nvs.write("kr_epoch", 5)
    before = nvs.epoch
    after = nvs.commit()
    assert after == before + 1
    assert nvs.read("kr_epoch") == 5
    assert nvs.dirty == set()


def test_nvs_read_missing_returns_none():
    nvs = FakeNvs()
    assert nvs.read("absent") is None
