"""Off-target unit tests mirroring meshx_compat_matrix.c unit test hook (cmd_id 1-3)."""

PRODUCER = 1
CONSUMER = 2
BIDIRECTIONAL = 3

SUCCESS = 0
INVALID_ARG = -1
ROLE_COLLISION = -2
UNSUPPORTED_FUNC_ID = -3
INCOMPATIBLE_TRAIT = -4

VARIANT_A = 0x01
VARIANT_B = 0x02

FUNC_ID_PRIMARY = 0x0001
FUNC_ID_SECONDARY = 0x0002


def compat_validate(src_desc, dst_desc, func_id):
    if not src_desc or not dst_desc:
        return INVALID_ARG

    src_can_produce = src_desc["role"] in (PRODUCER, BIDIRECTIONAL)
    dst_can_consume = dst_desc["role"] in (CONSUMER, BIDIRECTIONAL)
    if not src_can_produce or not dst_can_consume:
        return ROLE_COLLISION

    src_has_func = func_id in src_desc["func_ids"]
    dst_has_func = func_id in dst_desc["func_ids"]
    if not src_has_func or not dst_has_func:
        return UNSUPPORTED_FUNC_ID

    var_lut = [
        (VARIANT_A, VARIANT_A),
        (VARIANT_B, VARIANT_B),
    ]
    for sv, dv in var_lut:
        if sv == src_desc["variant"] and dv == dst_desc["variant"]:
            return SUCCESS
    return INCOMPATIBLE_TRAIT


def test_role_collision():
    src = {"role": PRODUCER, "func_ids": [FUNC_ID_PRIMARY], "variant": VARIANT_A}
    dst = {"role": PRODUCER, "func_ids": [FUNC_ID_PRIMARY], "variant": VARIANT_A}
    assert compat_validate(src, dst, FUNC_ID_PRIMARY) == ROLE_COLLISION


def test_valid_pair():
    src = {"role": PRODUCER, "func_ids": [FUNC_ID_PRIMARY], "variant": VARIANT_A}
    dst = {"role": CONSUMER, "func_ids": [FUNC_ID_PRIMARY], "variant": VARIANT_A}
    assert compat_validate(src, dst, FUNC_ID_PRIMARY) == SUCCESS


def test_missing_func_id():
    src = {"role": PRODUCER, "func_ids": [FUNC_ID_PRIMARY], "variant": VARIANT_A}
    dst = {"role": CONSUMER, "func_ids": [FUNC_ID_SECONDARY], "variant": VARIANT_A}
    assert compat_validate(src, dst, FUNC_ID_PRIMARY) == UNSUPPORTED_FUNC_ID


def test_null_desc():
    src = {"role": PRODUCER, "func_ids": [FUNC_ID_PRIMARY], "variant": VARIANT_A}
    assert compat_validate(None, src, FUNC_ID_PRIMARY) == INVALID_ARG
    assert compat_validate(src, None, FUNC_ID_PRIMARY) == INVALID_ARG
