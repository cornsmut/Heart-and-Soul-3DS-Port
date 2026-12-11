#!/usr/bin/env python3
"""The map tour's comparison as one HTML page (compare.py's results.tsv and
pictures): every map, worst first, each one that differs with its picture.

    make_report.py report_dir build_name > report_dir/index.html
"""
import html
import os
import sys

report, build = sys.argv[1], sys.argv[2]
rows = []
for line in open(os.path.join(report, "results.tsv")).read().splitlines()[1:]:
    index, name, share, note = (line.split("\t") + [""])[:4]
    rows.append((int(index), name, share, note))

def pretty(name):
    words = name.replace("MAP_", "").replace("_HNS", "").split("_")
    return " ".join(w.capitalize() for w in words)

differ = [r for r in rows if r[2] != "-" and os.path.exists(os.path.join(report, "%04d.jpg" % r[0]))]
same = [r for r in rows if r[2] != "-" and r not in differ]
missing = [r for r in rows if r[2] == "-"]

cards = []
for index, name, share, note in differ:
    cards.append(
        '<article class="card" id="m%04d"><header><h3>%s</h3><span class="pct">%.1f%% differs</span></header>'
        '<p class="meta">#%d · %s%s</p>'
        '<img loading="lazy" src="%04d.jpg" alt="GBA, 3DS and the differences for %s">'
        '</article>' % (index, html.escape(pretty(name)), float(share) * 100, index, html.escape(name),
                        (" · " + html.escape(note)) if note else "", index, html.escape(pretty(name))))

missing_items = "".join("<li><b>%s</b> (#%d) — %s</li>" % (html.escape(pretty(n)), i, html.escape(note or "no picture"))
                        for i, n, s, note in missing)
same_items = ", ".join(html.escape(pretty(n)) for i, n, s, note in same)

print("""<title>Map Tour Report</title>
<meta name="claude:viewport-fit-sides" content="cover">
<style>
:root { --bg:#f6f4ef; --fg:#1d1b17; --muted:#6b665c; --card:#fffdf8; --line:#e2ddd2; --accent:#b8322a; }
@media (prefers-color-scheme: dark) { :root:not([data-theme="light"]) { --bg:#16151a; --fg:#ece8e1; --muted:#a29d93; --card:#201f25; --line:#34323a; --accent:#ff6b5e; color-scheme: dark } }
:root[data-theme="dark"] { --bg:#16151a; --fg:#ece8e1; --muted:#a29d93; --card:#201f25; --line:#34323a; --accent:#ff6b5e; color-scheme: dark }
body { background:var(--bg); color:var(--fg); font:15px/1.5 Inter, system-ui, sans-serif;
  padding-left:max(16px, env(safe-area-inset-left, 0px)); padding-right:max(16px, env(safe-area-inset-right, 0px)); padding-block:24px; }
main { max-width:1000px; margin:0 auto; display:grid; gap:24px; }
h1 { margin:0; font-size:28px; text-wrap:balance } h2 { margin:0 0 8px; font-size:18px } h3 { margin:0; font-size:16px }
.lede { color:var(--muted); max-width:65ch; margin:4px 0 0 }
.stats { display:flex; flex-wrap:wrap; gap:12px }
.stat { background:var(--card); border:1px solid var(--line); border-radius:10px; padding:10px 14px; min-width:120px }
.stat b { display:block; font-size:24px } .stat span { color:var(--muted); font-size:13px }
.cards { display:grid; gap:16px }
.card { background:var(--card); border:1px solid var(--line); border-radius:12px; padding:14px; min-width:0 }
.card header { display:flex; justify-content:space-between; gap:8px; flex-wrap:wrap; align-items:baseline }
.pct { color:var(--accent); font-weight:600; font-variant-numeric:tabular-nums }
.meta { color:var(--muted); font-size:13px; margin:2px 0 10px; overflow-wrap:anywhere }
.card img { width:100%%; height:auto; border-radius:6px; image-rendering:pixelated; display:block }
.key { color:var(--muted); font-size:13px }
ul { margin:0; padding-left:20px } details { background:var(--card); border:1px solid var(--line); border-radius:12px; padding:12px 14px }
summary { cursor:pointer; font-weight:600 }
</style>
<main>
<header><h1>Map Tour Report</h1>
<p class="lede">Every Heart &amp; Soul map visited in the GBA build and the 3DS build (%s, Azahar), the player on each map's first warp at noon, no weather. Each card shows the GBA picture, the same area on the 3DS, and the pixels that differ in red, with the whole 3DS top screen below (the GBA's area outlined).</p></header>
<section class="stats">
<div class="stat"><b>%d</b><span>maps compared</span></div>
<div class="stat"><b>%d</b><span>differ</span></div>
<div class="stat"><b>%d</b><span>match</span></div>
<div class="stat"><b>%d</b><span>missing a picture</span></div>
</section>
<section><h2>Maps that differ, worst first</h2><p class="key">A map is listed when more than 0.5%% of the compared view differs. Cells painted in the edge painter and cells past the map's edge are not compared: the 3DS's own art comes first there.</p><div class="cards">%s</div></section>
<section><h2>Missing a picture</h2><ul>%s</ul></section>
<details><summary>Maps that match (%d)</summary><p>%s</p></details>
</main>""" % (html.escape(build), len(rows) - len(missing), len(differ), len(same), len(missing),
              "".join(cards) or "<p>None.</p>", missing_items or "<li>None.</li>", len(same), same_items))
