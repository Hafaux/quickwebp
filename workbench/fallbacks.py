"""Instrument a disposable build to exercise rejected joins on valid files."""

import ctypes as C
import json
import re
from pathlib import Path

from candidates import bench, build, load
from results_dir import artifact


def injected(src):
    # Hooks live only in the verification dylib. Counters are written by
    # the caller after workers join. A worker only reads the chosen mode.
    def insert(pattern, code):
        nonlocal src
        src, n = re.subn(pattern, lambda m: m.group(0) + "\n" + code, src)
        if n != 1:
            raise RuntimeError(f"Expected one test injection at {pattern}, found {n}")

    insert(
        r"#define SYNC_BYTES 128",
        """
    int test_mode;
    unsigned long long events[6];
    """,
    )
    insert(
        r"size_t logs\s*=\s*cache_bits[^;]*;",
        """
      events[0]++;
      if(test_mode==2)cap=32;
      if(test_mode==3)logs=0;
    """,
    )
    insert(r"const size_t budget\s*=\s*[^;]+;", "/* test budget */")
    src = src.replace("const size_t budget", "size_t budget")
    insert(r"/\* test budget \*/", "if(test_mode==1)budget=0;")
    insert(
        r"suffix\s*\*\s*tail\s*=\s*slices\s*\+\s*i\s*;",
        """
      events[1]++;
      events[2]+=!!tail->ok;
      if(test_mode==4 || (test_mode==5 && (i&1)))continue;
    """,
    )
    insert(
        r"if\s*\(bit_offset\(b\)\s*==\s*tail->join\s*&&[^{}]+\{",
        """
      if(test_mode==6)continue;
      events[3]++;
      events[4]+=tail->count;
      events[5]+=tail->log.count;
    """,
    )
    insert(r"b.pos\s*=\s*cut\s*-\s*SYNC_BYTES\s*;", "if(test_mode==7)b.pos=cut;")
    return src


def run():
    build("test_fallbacks", {"dec.c": injected(Path("native/dec.c").read_text())})
    lib = bench.library("test_fallbacks")
    force = C.c_int.in_dll(lib, "test_mode")
    values = (C.c_ulonglong * 6).in_dll(lib, "events")
    report = {}
    compact = bench.Codec(bench.tuned, 1, 1)
    examples = list(load())
    for _, _, img, files in examples:
        files["compact"] = compact.encode(img, True)
    fields = ("eligible", "visited", "ready", "joined", "pixels_used", "deferred")
    for setting in (2, 0):
        codec = bench.Codec(lib, 0, setting)
        cases = {}
        for i, name in enumerate(
            (
                "normal",
                "no_workspace",
                "tiny_slice",
                "no_log",
                "skip_all",
                "skip_alternate",
                "deny_join",
                "no_lead_in",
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
            cases["no_workspace"]["eligible"] > 0
            and cases["no_workspace"]["visited"] == 0
        )
        assert all(cases[k]["joined"] == 0 for k in ("skip_all", "deny_join"))
        assert cases["no_log"]["deferred"] == 0
        assert cases["tiny_slice"]["ready"] < cases["normal"]["ready"]
        if setting == 0:
            assert 0 < cases["skip_alternate"]["joined"] < cases["normal"]["joined"]
        print("workers", setting, "normal", cases["normal"], "all fault modes exact")
        report[str(setting)] = cases
    artifact("fallbacks.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    run()
