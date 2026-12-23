"""Build and reload a sheet of original pixel-art pickups. No asset downloads."""

import argparse
import base64
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
# The demo can run from a source checkout, a native archive or a wheel.
root = HERE.parents[1] if HERE.parts[-2:] == ("examples", "sprites") else HERE
if (root / "quicksprites.py").is_file():
    sys.path.insert(0, str(root))
elif not sys.flags.isolated and (root / "bindings/python/quicksprites.py").is_file():
    if any(
        (root / ".cache" / name).is_file()
        for name in ("quicksprites.dylib", "libquicksprites.so")
    ):
        sys.path.insert(0, str(root / "bindings/python"))
from quicksprites import Atlas, Batch, Surface, WebP, pack  # noqa: E402

# Three intensities per material plus white glints, plum outlines and shadow.
PALETTE = {
    "w": "fffce5",
    "k": "201731",
    "p": "52326b",
    "v": "9561ce",
    "l": "daa5fa",
    "r": "c02d65",
    "o": "ff6155",
    "s": "ffae83",
    "a": "cd633a",
    "y": "ffb731",
    "f": "ffec7a",
    "b": "235496",
    "t": "289ecc",
    "c": "5ce9e9",
    "m": "b8fff0",
}
ART = {
    "turbo": """
    ff
   fwwy
  fywyyy
  ywyaay
  cmmcct
  cwcctt
 tccccttb
 tbttttbb
 obbbkbbro
 sorrooros
 oorrkkroo
 rr ffyy r
    wfy
    fya
     y
""",
    "relay": """
       cc
      cwmt
      cctt
       bb
    yyyyyyyy
   yfwwyyyyya
   yakkpkkaya
   yackckcaya
   yakkpkkaya
   yaaaaaaaya
   fyffyyyyya
   aaaaaaaaab
     bt  bt
""",
    "prism": """
      m
     wmc
    mwmct
   mwwcttb
  mmwccttbb
 mwccctttbbb
 cttbbbbpppp
  cttbbpppv
   cctbppv
    ctbpv
     cbp
      b
""",
    "passkey": """
  fffy
 fwfyyy
 fy  fy
 yy  ya
 yfyyyyyyyyyyyyy
  yaaafffffyfyaa
          a  ya
          a  aa
""",
    "cell": """
  ttt
 tmcct
 bbbbb
 lwwwlv
 vlllpv
 vkkkpv
 vbtttv
 lccmtv
 lmwctv
 lccctv
 lctttv
 vbbbbb
 pvvvvp
""",
    "wing": """
        lw
      llwwv
    llwwwvp
  llwwlvvp
 llwwllvvplw
 lwwllvvvvvp
 vllllvvvpp
  vvvyyaap
   fffya
  ffwya
  fya
""",
    "beacon": """
     f
     y
  y  f  y
   fywfya
  fywwfyya
   oyfyoo
  ooorrrro
  orrrpprr
  rpppkppr
 llwwwwllvv
 pvvvvvvvvp
""",
    "coil": """
   llllvv
  lwwllvvv
 lwwvpppvvv
 lwvp   pvv
 llp     pv
 lvp     pp
 vvp     vp
 vvp     vp
 fyf     fy
 yya     ya
 aaa     aa
""",
    "feather": """
          ss
        swso
       swsoor
      swsoorr
     swooorr
    swooorr
   swooro
  swoorr
  worr
  oor
 fy
yy
a
""",
    "signal": """
          cm
     cm   wm
    cmct  mc
    cctt  ct
 mt cctt  ct
 mctccbt  cb
 ccttcbb  tb
 tbtbbbb  bb
""",
    "fuel": """
  yy
  aa
  mc
 mwwc
 mwmct
 mcccct
 ctttct
 crrooob
 cowsror
 coooorr
 trooorr
 brrrrpb
  bbbbb
""",
    "nova": """
      w
     ffy
     fyy
    fyyy
 fffywwyyyy
 fwfywwfyya
  yyyyyyaa
    yyaa
   yyyyya
   yya ya
   ya   a
""",
}


def sprite(art, scale=3):
    grid = art.strip("\n").splitlines()
    body = {
        (x + 2, y + 2): ink
        for y, line in enumerate(grid)
        for x, ink in enumerate(line)
        if ink != " "
    }
    outline = {
        (x + i, y + j) for x, y in body for i, j in ((-1, 0), (1, 0), (0, 1), (0, -1))
    }
    w = max(map(len, grid)) + 4
    h = len(grid) + 5
    tile = Surface(w, h)
    # Leave nonzero RGB behind zero coverage as a losslessness check.
    tile.clear((35, 19, 64, 0))
    data = tile.pixels

    def mark(x, y, ink, alpha=255):
        at = 4 * (y * w + x)
        data[at : at + 4] = bytes.fromhex(PALETTE[ink]) + bytes((alpha,))

    for x, y in outline:
        mark(x + 1, y + 1, "k", 85)
    for x, y in outline:
        mark(x, y, "k", 232)
    for (x, y), ink in body.items():
        mark(x, y, ink)
    return tile.transformed(size=(w * scale, h * scale))


def write_viewer(dest):
    """Keep the viewer usable as a single offline file."""
    layout = HERE / "index.html"
    if not layout.is_file():
        layout = HERE / "example.html"
    if not layout.is_file():
        return
    data = {"meta": json.loads((dest / "pickups.json").read_text(encoding="utf-8"))}
    for key in ("pickups", "upright"):
        data[key] = base64.b64encode((dest / f"{key}.webp").read_bytes()).decode()
    payload = json.dumps(data, separators=(",", ":")).replace("<", r"\u003c")
    head, tail = layout.read_text(encoding="utf-8").split("/*BEGIN_DATA*/")
    _, end = tail.split("/*END_DATA*/")
    page = head + "/*BEGIN_DATA*/" + payload + "/*END_DATA*/" + end
    (dest / "index.html").write_text(page, encoding="utf-8")


def build(dest):
    dest.mkdir(parents=True, exist_ok=True)
    sprites = {name: sprite(art) for name, art in ART.items()}
    # A mix of ready-to-draw pixels and compressed frames.
    inputs = {
        k: (s if i % 2 else WebP(s.to_webp()))
        for i, (k, s) in enumerate(sprites.items())
    }
    result = pack(inputs, max_size=(256, 256), padding=2, extrude=1, strategy="tight")
    data = result.image.to_webp(mode="compact")
    (dest / "pickups.webp").write_bytes(data)
    path = dest / "pickups.json"
    path.write_text(json.dumps(result.metadata(), indent=2) + "\n", encoding="utf-8")
    restored = Atlas.from_metadata(
        (dest / "pickups.webp").read_bytes(),
        json.loads(path.read_text(encoding="utf-8")),
    )
    if restored.image.rgba() != result.image.rgba():
        raise ValueError("The sheet did not round-trip")
    display = Batch(4 * 72, 3 * 76)
    for i, (name, original) in enumerate(sprites.items()):
        recovered = restored.extract(name)
        if recovered.rgba() != original.rgba():
            raise ValueError("Frame failed an exact pixel check", name)
        restored.draw(
            display,
            name,
            72 * (i % 4) + (72 - original.width) // 2,
            76 * (i // 4) + (76 - original.height) // 2,
        )
    (dest / "upright.webp").write_bytes(display.render().to_webp(mode="compact"))
    write_viewer(dest)
    turns = sum(f.rotated for f in result.frames.values())
    print(
        f"Recovered {len(inputs)} frames exactly. {turns} rotated. "
        f"{result.image.width} × {result.image.height} sheet, {len(data)} bytes."
    )
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("sprite-example"))
    build(parser.parse_args().out)


if __name__ == "__main__":
    main()
