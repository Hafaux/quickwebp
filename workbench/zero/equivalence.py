"""Check the two packed leaves against their exact pixel equations with Capstone and Z3.

This independent model only supports the A64 instructions in these reviewed
kernels. It rejects other forms. Zerolang checks memory access and the ABI.
"""

import argparse
import json
import re
from pathlib import Path

import capstone
import verify
import z3

BITS = {"b": 8, "h": 16, "s": 32, "d": 64}


def join(parts):
    """Lane zero or the lowest-addressed byte occupies the low bits."""
    return z3.Concat(*reversed(parts))


def lanes(v, bits):
    return [z3.Extract(i + bits - 1, i, v) for i in range(0, v.size(), bits)]


def interleave(a, b):
    return [x for pair in zip(a, b, strict=True) for x in pair]


def low64(v):
    return z3.Extract(63, 0, v)


def immediate(s):
    if not s.startswith("#"):
        raise ValueError(s)
    return int(s[1:], 0)


def read(memory, address, size):
    return join([memory[z3.simplify(address + i)] for i in range(size)])


def disassemble(code):
    decoder = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    items = {ins.address: (ins.mnemonic, ins.op_str) for ins in decoder.disasm(code, 0)}
    if list(items) != list(range(0, len(code), 4)):
        raise ValueError("Incomplete independent disassembly")
    return items


def execute(program, first, second, memory, take_shortcut=False):
    """Symbolically execute one complete path with arbitrary registers as inputs."""
    x = {"x0": first, "x1": second}
    vectors = {}
    condition = None
    path = z3.BoolVal(True)
    loads = []
    visited = set()
    pc = 0
    while pc not in visited:
        visited.add(pc)
        op, text = program[pc]
        d, *args = text.split(", ")
        pc += 4
        if op == "ret":
            return x, path, loads, visited
        if op == "cmp":
            condition = z3.ULT(x[d], immediate(args[0]))
        elif op == "b.lo":
            if condition is None:
                raise ValueError("Missing comparison")
            path = condition if take_shortcut else z3.Not(condition)
            if take_shortcut:
                pc = immediate(d)
        elif op == "add" and d.startswith("x"):
            a, b = args
            x[d] = x[a] + (immediate(b) if b.startswith("#") else x[b])
        elif op == "mov" and args[0].endswith(".d[0]"):
            x[d] = low64(vectors[args[0].split(".")[0]])
        elif op in ("mov", "movk") and args[0].startswith("#"):
            target = "x" + d[1:]
            shift = immediate(args[1].removeprefix("lsl ")) if len(args) == 2 else 0
            value = z3.BitVecVal(immediate(args[0]) << shift, 64)
            if op == "movk":
                value = (x[target] & ~(0xFFFF << shift)) | value
            x[target] = value if d.startswith("x") else value & 0xFFFFFFFF
        elif op == "ldp":
            m = re.fullmatch(r"(q\d+), (q\d+), \[(x\d+)(?:, (#[^\]]+))?\]", text)
            if not m:
                raise ValueError(text)
            first_q, second_q, reg, off = m.groups()
            addr = x[reg] + (immediate(off) if off else 0)
            for i, reg in enumerate((first_q, second_q)):
                loads.append(addr + i * 16)
                vectors["v" + reg[1:]] = read(memory, loads[-1], 16)
        elif op == "addv":
            bits = BITS[d[0]]
            value = sum(lanes(vectors[args[0].split(".")[0]], bits))
            vectors["v" + d[1:]] = z3.ZeroExt(128 - bits, value)
        else:
            reg, fmt = d.split(".")
            bits = BITS[fmt[-1]]
            if int(fmt[:-1]) * bits != 128:
                raise ValueError(text)
            if op == "dup":
                value = z3.Extract(bits - 1, 0, x["x" + args[0][1:]])
                vectors[reg] = join([value] * (128 // bits))
                continue
            a = lanes(vectors[args[0].split(".")[0]], bits)
            if op == "shl":
                vectors[reg] = join([v << immediate(args[1]) for v in a])
                continue
            b = lanes(vectors[args[1].split(".")[0]], bits)
            if op == "cmeq":
                ones = z3.BitVecVal(-1, bits)
                out = [z3.If(v == w, ones, 0) for v, w in zip(a, b, strict=True)]
            elif op == "and":
                out = [v & w for v, w in zip(a, b, strict=True)]
            elif op == "orr":
                out = [v | w for v, w in zip(a, b, strict=True)]
            elif op == "zip1":
                out = interleave(a[: len(a) // 2], b[: len(b) // 2])
            elif op == "uzp1":
                out = a[::2] + b[::2]
            elif op == "trn1":
                out = interleave(a[::2], b[::2])
            else:
                raise ValueError((op, text))
            vectors[reg] = join(out)
    raise ValueError("Unexpected loop")


def match_mask(mem, a, b):
    flags = []
    for i in range(64):
        equal = read(mem, a + 4 * i, 4) == read(mem, b + 4 * i, 4)
        flags.append(z3.If(equal, z3.BitVecVal(1, 1), z3.BitVecVal(0, 1)))
    return join(flags)


def require_unsat(test):
    solver = z3.Solver()
    solver.set(timeout=60000)
    solver.add(z3.simplify(test))
    result = solver.check()
    if result != z3.unsat:
        raise ValueError(f"Equivalence not established ({result})")


def check(code, dual):
    program = disassemble(code)
    a, b = z3.BitVecs("first second", 64)
    memory = z3.Array("pixels", z3.BitVecSort(64), z3.BitVecSort(8))
    covered = set()
    reports = []
    for short in [False] if dual else [True, False]:
        x, path, loads, visited = execute(program, a, b, memory, short)
        covered.update(visited)
        if dual:
            expected = [match_mask(memory, a + 4, a), match_mask(memory, a + 4, b)]
            domain = z3.BoolVal(True)
        else:
            expected = [
                z3.BitVecVal(0, 64) if short else match_mask(memory, a, a + b - 256)
            ]
            domain = z3.ULE(b, verify.LIMIT)
            require_unsat(path != (z3.ULT(b, 256) if short else z3.UGE(b, 256)))
        if short and loads:
            raise ValueError("Unexpected load from the empty path")
        for i, reference in enumerate(expected):
            require_unsat(z3.And(domain, path, x[f"x{i}"] != reference))
        reports.append(
            dict(
                short=short,
                loads=len(loads),
                outputs=len(expected),
                counterexample="unsat",
            )
        )
    if covered != set(program):
        raise ValueError("Unmodeled instructions")
    # Negative control. Model an incorrect permutation only in the symbolic
    # interpreter. There is no modification or execution of the native code.
    wrong = program.copy()
    offset = next(i for i, (op, _) in wrong.items() if op == "trn1")
    wrong[offset] = ("zip1", wrong[offset][1])
    broken, path, _, _ = execute(wrong, a, b, memory)
    test = z3.Solver()
    test.set(timeout=60000)
    test.add(path, a == 1024, b == (2048 if dual else 512))
    test.add(broken["x0"] != expected[0])
    if test.check() != z3.sat:
        raise ValueError("The negative control should differ from the correct mask")
    return dict(instructions=len(program), paths=reports, wrong_permutation="sat")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zero", default="zero")
    parser.add_argument("--dest", type=Path, default=Path(".work/zero"))
    args = parser.parse_args()
    args.dest.mkdir(exist_ok=True, parents=True)
    report = dict(
        capstone=capstone.__version__,
        z3=z3.get_version_string(),
        equal64_sha256=verify.DIGEST,
        neighbors_sha256=verify.BOTH_DIGEST,
    )
    for name in ("equal64", "neighbors"):
        dual = name == "neighbors"
        code = verify.verify(args.zero, args.dest, dual)
        report[name] = check(code, dual)
        print(name, report[name], flush=True)
    (args.dest / "equivalence.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
