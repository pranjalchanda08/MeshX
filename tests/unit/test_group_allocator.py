"""Off-target unit tests mirroring meshx_group_allocator.c unit test hook (cmd_id 1-3)."""

GROUP_START = 0xC000
GROUP_MASK = 0x03FF

PRODUCER = 1
CONSUMER = 2
UNKNOWN = 0
TOPOLOGY_1_TO_N = 2
TOPOLOGY_N_TO_1 = 3

ADDR_UNASSIGNED = 0x0000
ADDR_PROVISIONER_DEFAULT = 0x0001
ADDR_ANCHOR_MAX_7BIT = 0x07FF
ADDR_ANCHOR_WRAP = 0x0800
ADDR_LOCAL = 0x0002
ADDR_PEER = 0x0003
ADDR_TEST_ALT = 0x0005
ADDR_MAX_UNICAST = 0x7FFF

GROUP_ADDR_ANCHOR_1 = 0xC001
GROUP_ADDR_ANCHOR_2 = 0xC002
GROUP_ADDR_MAX = 0xC3FF
GROUP_ADDR_WRAP = 0xC000

STATE_FREE = 0
STATE_ASSIGNED = 2


def derive_from_anchor(anchor_unicast):
    return GROUP_START + (anchor_unicast & GROUP_MASK)


def resolve_anchor_topology(local_unicast, peer_unicast, local_role, peer_role, topology):
    if topology == TOPOLOGY_N_TO_1:
        if local_role == CONSUMER:
            return local_unicast
        if peer_role == CONSUMER:
            return peer_unicast
    if local_role == PRODUCER:
        return local_unicast
    if peer_role == PRODUCER:
        return peer_unicast
    if local_role == CONSUMER:
        return local_unicast
    if peer_role == CONSUMER:
        return peer_unicast
    return local_unicast if local_unicast < peer_unicast else peer_unicast


def test_derive_from_anchor():
    assert derive_from_anchor(ADDR_PROVISIONER_DEFAULT) == GROUP_ADDR_ANCHOR_1
    assert derive_from_anchor(ADDR_LOCAL) == GROUP_ADDR_ANCHOR_2
    assert derive_from_anchor(ADDR_ANCHOR_MAX_7BIT) == GROUP_ADDR_MAX
    assert derive_from_anchor(ADDR_ANCHOR_WRAP) == GROUP_ADDR_WRAP


def test_resolve_anchor_1_to_n():
    # Producer is anchor
    assert resolve_anchor_topology(ADDR_LOCAL, ADDR_PEER, PRODUCER, CONSUMER, TOPOLOGY_1_TO_N) == ADDR_LOCAL


def test_resolve_anchor_n_to_1():
    # Consumer is anchor: local is consumer => local is anchor
    assert resolve_anchor_topology(ADDR_LOCAL, ADDR_PEER, CONSUMER, PRODUCER, TOPOLOGY_N_TO_1) == ADDR_LOCAL
    # Peer is consumer => peer is anchor
    assert resolve_anchor_topology(ADDR_LOCAL, ADDR_PEER, PRODUCER, CONSUMER, TOPOLOGY_N_TO_1) == ADDR_PEER


def test_resolve_anchor_fallback_lowest():
    assert resolve_anchor_topology(ADDR_TEST_ALT, ADDR_PEER, UNKNOWN, UNKNOWN, UNKNOWN) == ADDR_PEER


class FakeSparseMap:
    def __init__(self):
        self.states = {ADDR_UNASSIGNED: STATE_ASSIGNED, ADDR_PROVISIONER_DEFAULT: STATE_ASSIGNED}
        self.initialized = False

    def get_state(self, addr):
        if not self.initialized:
            self.initialized = True
        if addr > ADDR_MAX_UNICAST:
            return STATE_ASSIGNED
        return self.states.get(addr, STATE_FREE)

    def set_state(self, addr, state):
        self.states[addr] = state
        return 0  # MESHX_SUCCESS


def test_sparse_addr_get_set():
    m = FakeSparseMap()
    assert m.get_state(ADDR_LOCAL) == STATE_FREE
    assert m.set_state(ADDR_LOCAL, STATE_ASSIGNED) == 0  # MESHX_SUCCESS
    assert m.get_state(ADDR_LOCAL) == STATE_ASSIGNED
    m.set_state(ADDR_LOCAL, STATE_FREE)  # roll back FREE
    assert m.get_state(ADDR_LOCAL) == STATE_FREE
