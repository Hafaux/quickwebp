"""Force the speculative VP8L reader back to serial decoding on valid files."""

import ctypes as C
import json
from pathlib import Path

from candidates import bench, build, load
from results_dir import artifact


def injected(src):
    # Workers read the selected mode. Only the controlling caller writes
    # counters, after joining the corresponding workers.
    def insert(old, new):
        nonlocal src
        if src.count(old) != 1:
            raise RuntimeError(f"Expected one test injection at {old}")
        src = src.replace(old, new)

    insert(
        "#define QUICKWEBP_READ_SLICES_H",
        """#define QUICKWEBP_READ_SLICES_H
int test_mode;
unsigned long long events[6];""",
    )
    insert(
        "const int cap = 3 * (total / jobs) + 128;",
        """events[0]++;
  if (test_mode == 1) return 0;
  const int cap = test_mode == 2 ? 32 : 3 * (total / jobs) + 128;""",
    )
    insert(
        "size_t at = align_slice(b, s, target);",
        "size_t at = test_mode == 3 ? target : align_slice(b, s, target);",
    )
    insert(
        "const Slice *p = parts + j;",
        """const Slice *p = parts + j;
    events[1]++;
    events[2] += p->count >= 0;
    if (test_mode == 4 || (test_mode == 5 && j == 1)) break;
    if (test_mode == 6 && j) ++parts[j].first;""",
    )
    insert(
        "start += p->count;",
        """events[3]++;
    events[4] += p->count;
    events[5] += (cap - p->events) / 3;
    start += p->count;""",
    )
    return src


def run():
    source = "src/vp8l/read_slices.h"
    build("test_fallbacks", {source: injected(Path(source).read_text())})
    lib = bench.library("test_fallbacks")
    force = C.c_int.in_dll(lib, "test_mode")
    values = (C.c_ulonglong * 6).in_dll(lib, "events")
    report = {}
    examples = list(load())
    for name, mode in (("quick_fast", 0), ("compact", 1)):
        codec = bench.Codec(bench.tuned, mode, 1)
        for _, _, img, files in examples:
            files[name] = codec.encode(img, True)
    fields = ("eligible", "visited", "ready", "joined", "pixels_used", "deferred")
    for setting in (2, 0):
        codec = bench.Codec(lib, 0, setting)
        cases = {}
        for i, name in enumerate(
            (
                "normal",
                "no_workspace",
                "tiny_slice",
                "no_lead_in",
                "skip_all",
                "first_only",
                "deny_join",
            )
        ):
            force.value = i
            C.memset(values, 0, C.sizeof(values))
            count = 0
            for group, key, img, files in examples:
                out = C.create_string_buffer(len(img[2]))
                for source, data in files.items():
                    C.memset(out, 0xA9, len(out))
                    codec.decode(img, data, out)
                    assert out.raw == img[2], (name, group, key, source, setting)
                    count += 1
            cases[name] = {"files": count, **dict(zip(fields, values))}
        assert cases["normal"]["joined"] > 0 and cases["normal"]["deferred"] > 0
        assert (
            cases["no_workspace"]["eligible"] and not cases["no_workspace"]["visited"]
        )
        assert cases["skip_all"]["joined"] == 0
        assert 0 < cases["first_only"]["joined"] < cases["normal"]["joined"]
        assert cases["deny_join"]["joined"] == cases["first_only"]["joined"]
        assert cases["tiny_slice"]["ready"] < cases["normal"]["ready"]
        print("workers", setting, "normal", cases["normal"], "all fault modes exact")
        report[str(setting)] = cases
    artifact("fallbacks.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    run()
