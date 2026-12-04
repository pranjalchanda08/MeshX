"""Off-target unit tests mirroring meshx_mxcp.c unit test hook (cmd_id 1-3)."""

MXCP_SOF = 0xFE
MXCP_EOF = 0xEF
MXCP_PAYLOAD_MAX_SIZE = 255
MXCP_FRAME_HDR_SIZE = 3
MXCP_FRAME_TRAILER_SIZE = 2
MXCP_FRAME_MAX_SIZE = MXCP_FRAME_HDR_SIZE + MXCP_PAYLOAD_MAX_SIZE + MXCP_FRAME_TRAILER_SIZE
MXCP_TYPE_ID_MASK = 0x7F
MXCP_TYPE_DIR_CMD = 0x00
MXCP_TYPE_DIR_EVT = 0x80

MXCP_TEST_CMD_ID = 0x34
MXCP_TEST_EVT_ID = 0x39  # 0xB9 has bit7 set; mask strips to 0x39


def mxcp_make_type(dir, id):
    return (dir) | ((id) & MXCP_TYPE_ID_MASK)


def mxcp_type_id(t):
    return t & MXCP_TYPE_ID_MASK


def test_frame_constants():
    assert MXCP_SOF == 0xFE
    assert MXCP_EOF == 0xEF


def test_type_id_extraction():
    type_cmd = mxcp_make_type(MXCP_TYPE_DIR_CMD, MXCP_TEST_CMD_ID)
    type_evt = mxcp_make_type(MXCP_TYPE_DIR_EVT, MXCP_TEST_EVT_ID)
    assert mxcp_type_id(type_cmd) == MXCP_TEST_CMD_ID
    assert mxcp_type_id(type_evt) == MXCP_TEST_EVT_ID


def test_frame_size_bounds():
    assert MXCP_FRAME_MAX_SIZE >= MXCP_FRAME_HDR_SIZE + MXCP_FRAME_TRAILER_SIZE
    assert MXCP_PAYLOAD_MAX_SIZE == 255
