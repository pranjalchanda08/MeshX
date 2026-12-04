"""Off-target unit tests for the 15-bit sparse bitmap address allocator.

Mirrors `meshx_sparse_addr_map_t` page/bitmap logic from
main/component/meshx/ble_mesh/common/src/meshx_group_allocator.c
without requiring a device.
"""

PAGE_BITS = 128  # 128 addresses per page, 2 bits each -> 32 bytes per page
ADDR_MASK_LOW_7BITS = 0x7F  # Mask for lower 7 bits of a 16-bit address
UNICAST_ADDR_START = 0x0002  # Start of unified 15-bit unicast address space
UNICAST_ADDR_END = 0x7FFF  # End of unified 15-bit unicast address space
ADDR_UNASSIGNED = 0x0000  # Unassigned address
ADDR_PROVISIONER_DEFAULT = 0x0001  # Provisioner default/gateway address
ADDR_TEST_1 = 0x0001  # Test address 1
ADDR_TEST_2 = 0x0002  # Test address 2
ADDR_TEST_MAX_7BIT = 0x007F  # Max 7-bit offset value


def alloc_index(addr):
    return addr >> 7


def bit_offset(addr):
    return (addr & ADDR_MASK_LOW_7BITS) * 2


def test_bitmap_bounds():
    # Address space UNICAST_ADDR_START .. UNICAST_ADDR_END
    assert alloc_index(UNICAST_ADDR_START) == 0
    assert alloc_index(UNICAST_ADDR_END) == (UNICAST_ADDR_END >> 7)


def test_bit_offset():
    assert bit_offset(ADDR_UNASSIGNED) == 0
    assert bit_offset(ADDR_TEST_1) == 2
    assert bit_offset(ADDR_TEST_MAX_7BIT) == 254


def test_page_count():
    # UNICAST_ADDR_START..UNICAST_ADDR_END => 32766 addresses => 256 pages (128 addr/page)
    import math

    assert math.ceil((UNICAST_ADDR_END - UNICAST_ADDR_START + 1) / PAGE_BITS) == 256
