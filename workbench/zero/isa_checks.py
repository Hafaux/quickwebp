"""Check isolated SIMD instructions against the same profile as the encoder leaves."""

import argparse
import hashlib
import json
import re
import subprocess
from collections import Counter
from pathlib import Path

from capstone import CS_ARCH_ARM64, CS_MODE_ARM, Cs
from verify import PROFILE, PROJECT

# All probes have three initialized vector operands and a scalar return.
INSTRUCTIONS = {
    "add": 0x4E228420,
    "addp": 0x4E22BC20,
    "udot": 0x6E829420,
    "uabd": 0x6E227420,
    "rbit": 0x6E605820,
    "tbl": 0x4E020020,
}


def probe(tool, directory, op, word):
    code = [0x4F00E420, 0x4F00E441, 0x4F00E462, word, 0x4E083C00, 0xD65F03C0]
    raw = b"".join(v.to_bytes(4, "little") for v in code)
    instructions = list(Cs(CS_ARCH_ARM64, CS_MODE_ARM).disasm(raw, 0))
    if len(instructions) != len(code) or instructions[3].mnemonic != op:
        raise ValueError(f"Different disassembly for {op}")
    rows = [
        f"{i.address:04x}: {i.bytes.hex(' ')}  ; {i.mnemonic} {i.op_str}".rstrip()
        for i in instructions
    ]
    file = directory / (op + ".hex")
    file.write_text("\n".join(rows) + "\n")
    proc = subprocess.run(
        [
            tool,
            "verify-leaf",
            "--target",
            "linux-aarch64",
            "--profile",
            PROFILE,
            "--file",
            file,
        ],
        capture_output=True,
        text=True,
    )
    result = json.loads(proc.stdout)
    if result["ok"] != (proc.returncode == 0):
        raise ValueError(proc.stderr)
    if not result["ok"] and result.get("code") not in {
        "opcode-not-allowed",
        "undecodable",
    }:
        raise ValueError(result)
    if op in ("add", "tbl", "uabd") and not result["ok"]:
        raise ValueError(f"Positive control failed for {op}")
    return dict(
        instructions=rows,
        hex=raw.hex(),
        accepted=result["ok"],
        reason=result.get("code"),
        message=result.get("message"),
    )


def run(tool, lib, dest):
    folder = dest / "probes"
    folder.mkdir(exist_ok=True, parents=True)
    ops = {k: probe(tool, folder, k, v) for k, v in INSTRUCTIONS.items()}
    text = subprocess.check_output(["xcrun", "otool", "-tvV", "-j", lib], text=True)
    counts = Counter(
        re.findall(
            r"^[0-9a-f]+\s+[0-9a-f]{8}\s+([a-z0-9]+\.[0-9]+[bhds])\s", text, re.M
        )
    )
    relevant = {k: counts[k] for k in sorted(counts) if k.split(".")[0] in ops}
    report = dict(
        tool=subprocess.check_output([tool, "--version"], text=True).strip(),
        profile=PROFILE,
        probes=ops,
        library_sha256=hashlib.sha256(lib.read_bytes()).hexdigest(),
        static_vector_instructions=relevant,
    )
    (dest / "isa.json").write_text(json.dumps(report, indent=2) + "\n")
    print({k: v["accepted"] for k, v in ops.items()})
    print(relevant)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--zero", default="zero")
    p.add_argument("--dest", type=Path, default=PROJECT / ".work/zero")
    p.add_argument("--lib", type=Path, default=PROJECT / ".cache/tuned.dylib")
    args = p.parse_args()
    run(args.zero, args.lib, args.dest)
