"""Write a self-contained, interactive summary from the checked native report."""

import argparse
import json
from pathlib import Path

COLLECTIONS = {
    "photo_tecnick": "Tecnick photos",
    "photo_wikipedia": "Wikipedia photos",
    "pngimg": "PNGimg collection",
    "screenshot_game": "Game screenshots",
    "screenshot_web": "Web screenshots",
    "icon_64": "64 px icons",
    "icon_512": "512 px icons",
    "textures_photo": "Photo textures",
    "textures_plants": "Plant textures",
    "textures_pk": "Texture pack",
    "textures_pk01": "Texture pack 01",
    "textures_pk02": "Texture pack 02",
}

PAGE = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Lossless WebP measurements</title>
<style>
*{box-sizing:border-box}
html,body{margin:0}
body{color:var(--foreground,CanvasText);font:14px/1.45 var(--font-sans,system-ui,sans-serif);font-variant-numeric:tabular-nums}
main{max-width:820px;margin:0 auto}
.top,.choices,.bottom{display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap}
.choices{justify-content:start;gap:4px}
button,select{font:inherit;font-weight:550;background:transparent;color:inherit;cursor:pointer;border:1px solid var(--border,GrayText);border-radius:calc(var(--radius,10px) * .75);padding:6px 12px}
select{max-width:100%;padding-right:7px;min-height:34px}
option{background:var(--popover,Canvas);color:var(--popover-foreground,CanvasText)}
button[aria-pressed=true]{color:var(--primary-foreground,HighlightText);background:var(--primary,Highlight);border-color:transparent}
:focus-visible{outline:2px solid var(--ring,Highlight);outline-offset:3px}
#lead{display:flex;align-items:center;gap:15px;margin-top:22px;margin-bottom:9px}
#metric{font-size:clamp(30px,5vw,39px);line-height:1.04;font-weight:675;letter-spacing:-.04em}
#detail{font-size:14px;font-weight:540;max-width:350px}
#subtitle,.bottom,#note{font-size:12px;color:var(--muted-foreground,GrayText)}
#plot{padding:10px 0}
.bar{display:grid;grid-template-columns:155px 1fr 85px;align-items:center;gap:12px;height:40px}
.track{height:13px;border-radius:4px;background:color-mix(in srgb,var(--foreground,CanvasText) 6%, transparent)}
.fill{height:13px;border-radius:4px;background:var(--chart-3,GrayText)}
.fill.primary{background:var(--chart-1,Highlight)}
.fill.secondary{background:var(--chart-2,LinkText)}
.name{white-space:nowrap;font-size:13px}
.primaryText{font-weight:650}
.value{text-align:right;font-size:13px}
#note{margin:0 0 12px;min-height:18px}
.bottom{border-top:1px solid var(--border,GrayText);padding-top:10px}
@media (max-width:495px){
  .choices,select{width:100%}button{flex:1}
  #lead{margin-top:20px;gap:12px}
  #detail{font-size:13px}
  .bar{grid-template-columns:126px 1fr 67px;gap:7px;height:37px}
  .name,.value{font-size:12px}
  .fill,.track{height:12px}
  .bottom{gap:4px}
}
</style>
</head>
<body>
<main>
<div class="top">
  <div class="choices" role="group" aria-label="Measurement">
    <button data-view="save" aria-pressed="true">Save time</button>
    <button data-view="open" aria-pressed="false">Open time</button>
    <button data-view="size" aria-pressed="false">File size</button>
  </div>
  <select id="pool" aria-label="Image collection"></select>
</div>
<section aria-live="polite">
  <div id="lead"><span id="metric"></span><span id="detail"></span></div>
  <div id="subtitle"></div>
  <div id="plot" role="list"></div>
  <p id="note"></p>
</section>
<div class="bottom"><span id="context"></span><span id="legend"></span></div>
</main>
<script>
const data=__MEASUREMENTS__;
const el=id=>document.getElementById(id);
const whole=n=>n.toLocaleString("en-US");
const buttons=[...document.querySelectorAll("button[data-view]")];
let view="save";
function draw(){
 const selected=data.sets[Number(el("pool").value)];
 const size=view==="size", open=view==="open";
 const img=selected.images;
 const record=selected[view];
 const entries=record.rows;
 const largest=Math.max(...entries.map(r=>r[1]));
 const seconds=largest>=1000;
 const divisor=size?1e6:seconds?1000:1;
 const units=size?" MB":seconds?" s":" ms";
 const show=n=>(n/divisor).toLocaleString("en-US",{minimumFractionDigits:2,maximumFractionDigits:2})+units;
 const ratio=entries[1][1]/entries[0][1];
 const factor=n=>n.toFixed(2)+"×";
 const pct=n=>(100*n).toFixed(1)+"%";
 if(size){
   const relative=1-entries[0][1]/entries[1][1];
   el("metric").textContent=pct(Math.abs(relative));
   el("detail").textContent="Compact used "+(relative>=0?"less":"more")+" space than Fast across this collection";
   el("subtitle").textContent=whole(img)+" images · Same RGBA pixels · Total compressed size";
   el("note").textContent="Compact beat Fast on size for "+whole(selected.smaller)+" images and produced a larger file for "+whole(selected.larger)+".";
 }else{
   const action=open?"open":"save";
   const leader=open?"QuickWebP":"QuickWebP Fast";
   el("metric").textContent=factor(ratio);
   el("detail").textContent=leader+" vs "+entries[1][0]+" · "+pct(Math.abs(1-1/ratio))+(ratio>=1?" less":" more")+" time to "+action+" the same images";
   el("subtitle").textContent=open?whole(img)+" images × 5 encodings each · Total time to open":whole(img)+" images · Total time to save";
   el("note").textContent=leader+" beat every competing "+(open?"decoder":"encoder")+" on "+whole(record.wins)+" of "+whole(record.jobs)+(open?" files.":" images.");
 }
 el("plot").replaceChildren();
 const ordered=entries.map((r,i)=>[...r,i]).sort((a,b)=>a[1]-b[1]);
 for(const [name,value,idx] of ordered){
   const row=document.createElement("div");
   row.className="bar";row.setAttribute("role","listitem");
   const title=document.createElement("span");
   title.className="name"+(idx===0?" primaryText":"");
   title.textContent=name;
   const track=document.createElement("div");
   track.className="track";track.setAttribute("aria-hidden","true");
   const fill=document.createElement("div");
   fill.className="fill"+(idx===0?" primary":name.startsWith("QuickWebP")||name.startsWith("Fast ·")?" secondary":"");
   fill.style.width=(100*value/largest)+"%";
   track.append(fill);
   const v=document.createElement("span");
   v.className="value";v.textContent=show(value);
   row.append(title,track,v);
   el("plot").append(row);
 }
 el("context").textContent=size?"Lossless still WebP · 1 MB = 1,000,000 bytes":data.cpu+" · Three passes · In memory";
 el("legend").textContent="Shorter bars are better";
 for(const b of buttons)b.setAttribute("aria-pressed",b.dataset.view===view?"true":"false");
}
data.sets.forEach((s,i)=>el("pool").add(new Option(s.label+" ("+whole(s.images)+")",i)));
el("pool").addEventListener("change",draw);
buttons.forEach(b=>b.addEventListener("click",()=>{view=b.dataset.view;draw()}));
draw();
</script>
</body>
</html>
"""


def compact(label, r):
    enc, dec, sizes = r["encode"], r["decode_external"], r["sizes"]

    def timing(stats, own, label, alternatives):
        rival = stats["fastest"]
        ms = stats["ms"]
        return dict(
            jobs=stats["jobs"],
            wins=stats["wins"][own],
            rows=[
                (label, ms[own]),
                (rival, ms[rival]),
                *((name, ms[method]) for name, method in alternatives),
            ],
        )

    return dict(
        label=label,
        images=r["images"],
        smaller=r["compact_smaller"],
        larger=r["compact_larger"],
        save=timing(
            enc,
            "Fast auto",
            "QuickWebP Fast",
            [("QuickWebP Compact", "Compact auto"), ("Fast · 1 worker", "Fast 1")],
        ),
        open=timing(
            dec,
            "Quick auto",
            "QuickWebP",
            [
                ("QuickWebP · 1 worker", "Quick 1"),
                ("libwebp", "libwebp")
                if dec["fastest"] != "libwebp"
                else ("WPD auto", "WPD auto"),
            ],
        ),
        size=dict(
            rows=[
                ("QuickWebP Compact", sizes["compact"]),
                *(
                    [
                        ("QuickWebP Fast", sizes["quick_fast"]),
                        ("WLL Fast", sizes["fast"]),
                    ]
                    if "quick_fast" in sizes
                    else [("Fast & WLL Fast", sizes["fast"])]
                ),
                ("libwebp level 0", sizes["z0"]),
                ("libwebp level 6", sizes["z6"]),
            ]
        ),
    )


def main(folder, out):
    r = json.loads((folder / "qoi-native-report.json").read_text())
    cpu = json.loads((folder / "freeze.json").read_text())["cpu"]
    collections = [compact("All images", r)]
    for pool, label in COLLECTIONS.items():
        collections.append(compact(label, r["by_pool"][pool]))
    if sum(s["images"] for s in collections[1:]) != r["images"]:
        raise ValueError("Unexpected collection split")
    data = json.dumps(dict(cpu=cpu, sets=collections), ensure_ascii=False)
    out.parent.mkdir(exist_ok=True, parents=True)
    out.write_text(
        PAGE.replace("__MEASUREMENTS__", data.replace("<", "\\u003c")), encoding="utf-8"
    )


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--dest", type=Path, required=True)
    cli.add_argument(
        "--out", type=Path, default=Path(".work/release/QuickWebP-results.html")
    )
    args = cli.parse_args()
    main(args.dest, args.out)
