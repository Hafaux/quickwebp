"""Model the fixed top predictor as sums of named bytes modulo 256.

With known table indices, every output is a linear form over byte inputs.
Comparing the coefficient of every input is an exact equivalence check for
all possible pixels. The negative control swaps two channel indices.
"""

import argparse
import json
import re
from collections import Counter
from pathlib import Path

import verify

MASK = bytes.fromhex(
    "02 01 00 03 06 05 04 07 0a 09 08 0b 0e 0d 0c 0f"
    " 01 ff 01 ff 05 ff 05 ff 09 ff 09 ff 0d ff 0d ff"
)
ROW = 256


def unit(register, offset):
    return Counter({(register, offset): 1})


def expected(row, byte):
    # The above row has RGBA order. Residual words have B, G, R, A bytes.
    first, channel = byte & ~3, byte % 4
    form = unit(3, byte)
    for k in range(4, 5 + row):
        form += unit(k, first + (2, 1, 0, 3)[channel])
        if channel in (0, 2):
            form += unit(k, first + 1)
    return form


def operands(pattern, text):
    match = re.fullmatch(pattern, text)
    if not match:
        raise ValueError(f"Unknown operands {text}")
    return tuple(int(k or "0", 0) for k in match.groups())


def simulate(data, mask):
    import capstone

    reader = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    mem = {i: [unit(i, b) for b in range(ROW)] for i in range(3, 7)}
    mem[7] = list(mask)
    dst = [[None] * ROW for _ in range(3)]
    vectors = {}
    code = list(reader.disasm(data, 0))
    if len(code) * 4 != len(data):
        raise ValueError("Incomplete disassembly")
    if [(i.mnemonic, i.op_str) for i in code[-2:]] != [("mov", "x0, #0"), ("ret", "")]:
        raise ValueError("Unexpected return")
    for insn in code[:-2]:
        op, args = insn.mnemonic, insn.op_str
        if op in ("ldp", "stp"):
            a, b, base, offset = operands(
                r"q(\d+), q(\d+), \[x(\d+)(?:, #(0x[0-9a-f]+|\d+))?\]", args
            )
            if op == "ldp":
                if base not in mem or offset + 32 > len(mem[base]):
                    raise ValueError("Input range")
                vectors[a] = mem[base][offset : offset + 16]
                vectors[b] = mem[base][offset + 16 : offset + 32]
            else:
                if (
                    base >= 3
                    or offset + 32 > ROW
                    or any(v is not None for v in dst[base][offset : offset + 32])
                ):
                    raise ValueError("Unexpected or duplicate store")
                dst[base][offset : offset + 32] = vectors[a] + vectors[b]
        elif op == "tbl":
            d, a, b = operands(r"v(\d+)\.16b, \{v(\d+)\.16b\}, v(\d+)\.16b", args)
            vectors[d] = [
                vectors[a][idx] if idx < 16 else Counter() for idx in vectors[b]
            ]
        elif op == "add":
            d, a, b = operands(r"v(\d+)\.16b, v(\d+)\.16b, v(\d+)\.16b", args)
            vectors[d] = [x + y for x, y in zip(vectors[a], vectors[b], strict=True)]
        else:
            raise ValueError((op, args))
    if any(v is None for channel in dst for v in channel):
        raise ValueError("Incomplete stores")
    return [
        i * ROW + j
        for i, channel in enumerate(dst)
        for j, value in enumerate(channel)
        if value != expected(i, j)
    ]


def check(tool, dest):
    import capstone

    dest.mkdir(exist_ok=True, parents=True)
    data = verify.verify_leaf(tool, dest, "rows", verify.ROWS_DIGEST)
    errors = simulate(data, MASK)
    change = bytearray(MASK)
    change[0], change[2] = change[2], change[0]
    control = simulate(data, change)
    if errors or not control:
        raise ValueError((errors, len(control)))
    report = dict(
        sha256=verify.ROWS_DIGEST,
        capstone=capstone.__version__,
        mask=MASK.hex(),
        independent_input_bytes=4 * ROW,
        output_bytes=3 * ROW,
        differing_equations=len(errors),
        changed_control=len(control),
    )
    (dest / "row-equations.json").write_text(json.dumps(report, indent=2) + "\n")
    print(report)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--zero", default="zero")
    p.add_argument("--dest", type=Path, default=verify.PROJECT / ".work/zero")
    a = p.parse_args()
    check(a.zero, a.dest)
