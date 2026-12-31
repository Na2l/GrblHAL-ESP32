# RA_report.md — independent verification of Phase A (orientation & work zero, R1–R3)

Tester: card `va`. Plan: `tests/plan/RA_plan.md` (card `pa`). Fix under test: `main/index.html`
(card `ta`). This card owns test code and reports only: **no production file was modified**
(`main/index.html`, `main/*.c`, `docs/*` are untouched by this card — see §2 for the one test-code
change I did make, in `scripts/test_wizard_flow.mjs`).

**Verdict: R1 PASS, R2 PASS, R3 PASS.** The gate `bash tests/plan/ra_verify.sh` exits 0 (§7), and
the new walkthrough baseline is **168/172 page checks passed** with only the 4 pre-existing failures
named in RA_plan.md §1 (§5).

Everything below was re-derived on my own tree, not taken from the gate's word: `ra_gate.sh` was
run, but the key numbers were also measured by `tests/plan/ra_spot.mjs` (my own mock server, my own
pixel measurements) and by direct source/CAM reads (§3, §4).

---

## 1. What I ran (STEP 2), verbatim tails

```sh
bash tests/plan/ra_gate.sh
sh tests/run_host_tests.sh
sh tests/test_source_invariants.sh
PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers \
  PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs node scripts/test_wizard_flow.mjs
```

`bash tests/plan/ra_gate.sh` → **exit 0**, and the assertion count is 50 PASS / 0 FAIL:

```
all browser checks passed

RA GATE: PASSED - R1/R2/R3 hold on the current code
```

`sh tests/run_host_tests.sh` → **exit 0**:

```
GUARD 33 ok, 0 failed
```

`sh tests/test_source_invariants.sh` → **exit 0**:

```
GUARD 33 ok, 0 failed
```

Wizard walkthrough → **168/172 page checks passed**, 4 `FAIL` lines, no others:

```
PASS  no page errors during the walkthrough
*** BROWSER DISCONNECTED

168/172 page checks passed
failed: change bit shows the diameter the CAM assumed, the halt dialog is anchored at the bottom so it cannot hide the canvas, heightmap: probe carries centre and size, heightmap: area comes from the copper layer and fits inside it
```

The four `FAIL` lines in full (all pre-existing, all named in RA_plan.md §1, none touched by this
phase):

```
FAIL  change bit shows the diameter the CAM assumed
FAIL  the halt dialog is anchored at the bottom so it cannot hide the canvas
FAIL  heightmap: probe carries centre and size  (?action=probe&x=-5.000&y=5.000&sx=9.60&sy=9.60)
FAIL  heightmap: area comes from the copper layer and fits inside it  (?action=probe&x=-5.000&y=5.000&sx=9.60&sy=9.60)
```

Note on exit codes: `test_wizard_flow.mjs` exits **1** whenever *any* check fails, so it exits 1
with those 4 pre-existing failures even when nothing regressed. `ra_verify.sh` therefore judges the
summary line (`168/172`) and the exact failure list instead of the exit code — and it fails on any
failure that is not one of the 4 (§7).

---

## 2. STEP 1 — the escalated conflict in the test code (resolved)

`scripts/test_wizard_flow.mjs` asserted `/opposite side in Y/` against the rendered `#wizbody` text
of the Flip step, in **two** places:

- the default (offline) walk: line 2007-2008;
- the `--live-only` branch: line 815-816 (identical copy).

That phrase was the STALE, wrong guidance, and `ta`'s R2 fix removed it for good reason: the CAM
line is `mirror bottom -axis X` (`pcb-toolpath-helper/flatcam_gen.py:128`, comment `:126` "bottom
copper is machined after the board is flipped about X"), which per
`pcb-toolpath-helper/README.md:87-88` **flips the Y coordinates about the outline** — and the
flipped board is re-clamped on the same registration pins (`main/index.html:4801`, "the flipped
board sits on the same pins"; `:4789` "lands on the same pins"), which is the same envelope. The
mirror cancels the flip, so the bottom file's origin lands on the **same front-left corner**
(RA_plan.md §4). "Zero at the opposite side in Y" would have put the bottom cut off by the board
height, so keeping the old assertion would have pinned the bug in place as the expected behaviour.

Both sites were rewritten (still one `check()` each, so the total stays 172 — no check was silently
dropped) to assert the NEW, correct guidance, on the same rendered-`#wizbody`-after-`wizRender()`
pattern as the neighbouring checks, with `WIZ.hasBottom = true; WIZ.step = 9` (= the Flip page):

- names the X mirror axis (`/mirror(ed|s|ing)?\s+(in|about)?\s*X\b|-axis X/i`);
- keeps the origin corner where it is — `front-left` **and** a no-move claim
  (`does not move|stays on the same|same corner`);
- makes **no** Y-mirror claim (`mirrored in Y|mirrored about Y|flipped about Y|opposite side in Y|-axis Y`
  must all be absent).

The assertion also prints the three flags plus the rendered text when it fails, so a future text
change says exactly which of the three clauses broke.

Effect measured on the tree:

| state | walkthrough |
|---|---|
| before STEP 1 (stale assertion, post-fix page) | 167/172 — 5 failures, the 5th being `flip page tells the operator to zero at the opposite corner in Y` |
| after STEP 1 | **168/172** — only the 4 known pre-existing failures |

The rename is also visible in the run output: the check is now
`flip page names the X mirror axis and keeps the origin on the same front-left corner`.

---

## 3. Independent re-derivation (my own numbers, not the gate's)

`tests/plan/ra_spot.mjs` — my own harness (its own mocked `/api/*`, its own measurements; it does
not import or call `ra_gate.sh`). Exit 0 on the current tree.

**R1 — `pcb-test-gen/top.nc` parsed directly** (11390 `Y` words):

```
Y words: 11390, all > 0; Y range 1.1534..61.4066 mm
copper extent: X 3.6534..76.1466 (72.49 mm wide), Y 1.1534..61.4066 (60.25 mm tall) -> wider than tall
travel check: max X 76.15 < 300, max Y 61.41 < 180
```

**R1 — origin map, as the page renders it** (`originMapSVG()`, elements located by their paint
attributes, positions relative to the PCB rect):

```
board rect {x:126, y:85, w:78, h:70}
crosshair  {cx:126, cy:155}   -> fx = 0.000 (left edge), fy = 1.000 (near edge)
operator   {cx:180, cy:224}   -> below the board bottom (155), i.e. on the near side
labels: "machine bed 300 × 180", "PCB", "+X", "+Y", "WCS X0 Y0",
        "machine home (back-right)", "you (front of the machine)"
no "-Y" label anywhere
```

(fx/fy are fractions of the board rect: 0 = left/far edge, 1 = near/bottom edge. The old drawing
had the crosshair at (126,85), the FAR-left corner — it is now at (126,155), the near-left one.)

**R1/R3 — board view, real `top.nc`, both renderers** (canvas 640×360, the page's own
`parseToolpath` + `repaintCanvas`, wizard-preview marks shape `{wcs:{0,0}, pos:{mx:0,my:0,x:0,y:0},
board:null, noBoardRect:true}`). The crosshair is found as the only place where a long horizontal
and a long vertical green run cross (the renderer also writes its green legend "WCS (corner 1)" at
the top-left, so an average of green pixels mixes the legend with the crosshair — my first attempt
did exactly that and reported nonsense; the run detector is the honest one):

```
new renderer  (__paintNew = true):  crosshair arms 25x25 px at (31.0, 331.0)
    copper centroid (246.4, 175.0), copper bbox x 47..407, y 28..326
    -> whole copper RIGHT of the origin (47 > 31), whole copper ABOVE it (326 < 331)
    -> origin at the bottom-left of the view (31 of 640, 331 of 360)
    -> drawn copper 360 x 298 px, aspect 1.21 (G-code is 72.50 x 60.26 = 1.20: no transpose)
stock renderer (__paintNew unset):  crosshair arms 23x23 px at (31.0, 331.0)
    copper centroid (246.2, 176.4), copper bbox x 47..406, y 28..325
    -> same conclusions (aspect 1.21, drawn 359 x 297 px)
```

Both renderers therefore agree with the origin map and the jog pad: **origin near-left, +X right,
+Y up the screen (away)**.

**R2 — the Flip page text as rendered** (`#wizbody` after `wizRender()` at step 9), quoted verbatim:

> "Unclamp the board, turn it over about the front edge and re-clamp it. The bottom file is
> **mirrored in X** (the CAM flips Y about the outline), which cancels the flip: the origin corner
> **does not move** - it stays on the same **front-left** corner. Zero X/Y at that same corner on
> both sides. The heightmap belongs to the top side: it is discarded and Z must be zeroed again."

plus the slot card's own caption: "Front-left = closest to you, on your left. +X runs right, +Y runs
away from you." No `mirrored in Y`, no `flipped about Y`, no `opposite side in Y`, no `-axis Y`.

**R2 — the CAM output, generated here** (not prose: `flatcam_gen.tcl_script()` on a two-sided
project with an outline, run directly by me):

```
generated: mirror bottom -axis X -box profile
axis found: X
```

**R3 — heightmap matrix** (`HM = {state:'ready', n:3, z:[0,1,2,10,11,12,20,21,22]}`, `hmRender()`,
then the DOM cells of `#hmmatrix`, printed in DOM order):

```
+2.00 | +12.00 | +22.00
+1.00 | +11.00 | +21.00
+0.00 | +10.00 | +20.00
```

Top row = `iy = n-1` = the FAR side (`z[ix*3+2]`), bottom row = `iy = 0` = the origin side. A
transposed or vertically flipped matrix cannot produce this.

**R3 — heightmap probe canvas** (`wizHmPaint()` with the mocked asymmetric map n=2,
`z = [0, 55, 110, 165]`, cell centres sampled on a 300×300 canvas):

```
top-left     rgb(122,183,183)  teal        = z[0*2+1] = 55  (far-left)
top-right    rgb(245,90,60)    red         = z[1*2+1] = 165 (far-right, highest)
bottom-left  rgb(60,90,245)    blue        = z[0]     = 0   (near-left, origin)
bottom-right rgb(183,183,122)  yellow-green = z[1*2+0] = 110 (near-right)
```

**R3 — page boot**: no page errors on the mocked server during my whole run (the walkthrough's own
`no page errors during the walkthrough` check also passes).

**Source pins re-read by hand** (not by the gate):

```
grep -i -e back-left -e 'back left' -e farthest main/index.html   -> 0 hits
wizXYStep text: "Jog to the front-left corner of the board (closest to you, on the left) and zero
                here. +X runs to the right and +Y runs away from you, so the board extends right
                and away."
jog pad: ↑ data-jogp="..|y|1"  → "..|x|1"  ← "..|x|-1"  ↓ "..|y|-1"
board-view overlay: anchored at marks.board.miny - marks.wcs.y (index.html:2647, :2851);
                    no "far-left corner" and no marks.board.maxy - marks.wcs.y left
R3-6 pins: "n - 1 - iy" (index.html:4328) and "z[ix * hm.n + iy]" (index.html:5889) both present
CAM/docs: flatcam_gen.py:128 "mirror bottom -axis X"; README.md:92 and docs/pcb-wizard.md:30
          "(mirrored in X)"; index.html:4801 "the flipped board sits on the same pins"
```

---

## 4. Verdict per case (RA_plan.md §3–§5)

### R1 — zero at the front-left corner, +Y away

| # | Verdict | What I observed |
|---|---|---|
| R1-1 | PASS | `grep -i -e back-left -e "back left" -e farthest main/index.html` → **0 hits**; ra_gate part 1 agrees (no FAIL lines). |
| R1-2 | PASS | `wizXYStep`: "Jog to the **front-left** corner of the board (closest to you, on the left) and zero here." (§3). |
| R1-3 | PASS | Same step text keeps "+X runs to the right and +Y runs away from you, so the board extends right and away." |
| R1-4 | PASS | Origin map: board rect (126,85,78,70), crosshair (126,155) → fx 0.000 / fy 1.000 = NEAR-LEFT; operator (180,224) is below the board bottom 155. |
| R1-5 | PASS | SVG labels carry `+X` and `+Y` and **no** `-Y`. |
| R1-6 | PASS | Jog template attributes: ↑=`y\|1`, →=`x\|1`, ↓=`y\|-1`, ←=`x\|-1`; ra_gate part 2 clicks the live Move page and sees `axis=y&d=1.000` and `axis=x&d=1.000` reach `/api/jog`. |
| R1-7 | PASS | `top.nc`: 11390 Y words all positive, Y 1.1534..61.4066 (±0.001), copper X ≤ 76.15 / Y ≤ 61.41 inside the 300×180 bed. |
| R1-8 | PASS | Overlay anchored at `marks.board.miny - marks.wcs.y` (:2647, :2851); no `maxy - marks.wcs.y`; no "far-left corner" wording left in the file. |
| R1-9 | PASS | Both board renderers, real `top.nc`: crosshair (31,331) of 640×360, copper bbox x 47..407 / y 28..326 → entirely right of and above the origin; drawn aspect 1.21 vs G-code 1.20 (no transpose). |

### R2 — flip guidance names the real mirror axis

| # | Verdict | What I observed |
|---|---|---|
| R2-1 | PASS | `flatcam_gen.py:128` contains `mirror bottom -axis X` and `:126` "the board is flipped about X". |
| R2-2 | PASS | `docs/pcb-wizard.md:30` "bottom.nc bottom copper isolation (mirrored in X)"; `README.md:92` "(mirrored in X)". |
| R2-3 | PASS | Rendered flip text contains none of `mirrored in Y`, `mirrored about Y`, `flipped about Y`, `opposite side in Y`, `-axis Y`; the word is gone from `main/index.html` entirely (0 hits). |
| R2-4 | PASS | Rendered flip text names the axis: "The bottom file is **mirrored in X**". |
| R2-5 | PASS | The corner sentence is about this axis: "the origin corner **does not move** - it stays on the same **front-left** corner. Zero X/Y at that same corner on both sides." No sideways (X) movement claimed. |
| R2-6 | PASS | I generated the Tcl myself: `mirror bottom -axis X -box profile` (axis X), so the UI's axis matches the CAM's output, not prose. |

### R3 — one orientation convention everywhere (no regressions)

| # | Verdict | What I observed |
|---|---|---|
| R3-1 | PASS | Origin map: near-left origin (fx 0.000, fy 1.000), +Y away, operator at the bottom. |
| R3-2 | PASS | Board view, both renderers, real `top.nc`: origin near-left/bottom-left, whole copper right of and above it, drawn aspect 1.21 (matches the G-code's 1.20). |
| R3-3 | PASS | Jog pad: ↑=+Y, →=+X in the template and in the `/api/jog` calls the live page makes. |
| R3-4 | PASS | Matrix DOM order +2.00/+12.00/+22.00 then +1.00/+11.00/+21.00 then +0.00/+10.00/+20.00: far row on top, origin side at the bottom. |
| R3-5 | PASS | Probe canvas cells: top-left teal (z=55), top-right red (z=165), bottom-left blue (z=0), bottom-right yellow-green (z=110) — far row at the top. |
| R3-6 | PASS | Both pins still in the source: `n - 1 - iy` (:4328) and `z[ix * hm.n + iy]` (:5889). |
| R3-7 | PASS | No page errors during my boot/walkthrough; the walkthrough's `no page errors during the walkthrough` and `controller model: no motion invariant was broken` both pass. |

No production defect was found in R1/R2/R3: everything the plan expected now holds, and I found no
contradicting observation of my own (§3 is the evidence; the two FAILs my first pixel detector
reported were my own bug — see §6).

---

## 5. New baseline for later phases (recorded here so the next card can diff against it)

- Walkthrough: **168/172 page checks passed**, exit code **1** (by design: 4 failures remain).
- The 4 failures are the same pre-existing ones as RA_plan.md §1, in this order in the `failed:`
  line, and **nothing else may fail**:
  1. `change bit shows the diameter the CAM assumed`
  2. `the halt dialog is anchored at the bottom so it cannot hide the canvas`
  3. `heightmap: probe carries centre and size`
  4. `heightmap: area comes from the copper layer and fits inside it`
- `tests/plan/ra_gate.sh`: exit 0, 50/50 assertions.
- `tests/run_host_tests.sh`: exit 0, `GUARD 33 ok, 0 failed`.
- `tests/test_source_invariants.sh`: exit 0, `GUARD 33 ok, 0 failed`.
- `tests/plan/ra_spot.mjs`: exit 0, 31 independent observations (PASS lines).
- `scripts/test_wizard_flow.mjs` now asserts the corrected R2 flip guidance; the old
  `opposite side in Y` expectation is gone from both sites (offline walk and `--live-only`).

---

## 6. Notes for the lead (observations, nothing fixed here)

1. **The 4 walkthrough failures are still open** — they predate Phase A and are out of this card's
   scope (RA_plan.md §1 names them as the accepted baseline, not as things `ta` had to fix).
2. **Pixel detectors must isolate the crosshair.** `paintNewBoard` writes its legend
   `WCS (corner 1)` in the same `#3ddc84` green at the top-left of the canvas. Averaging every green
   pixel averages the legend with the crosshair and lands in the middle of the view. My first
   attempt did that and produced two false FAILs; `ra_spot.mjs` now requires a horizontal *and* a
   vertical green run to cross before it calls something the crosshair, which is a stricter
   criterion than the gate's (single longest run). Anyone extending the pixel checks should do the
   same.
3. **`test_wizard_flow.mjs` exits 1 while the 4 known failures exist**, so any wrapper that keys off
   its exit code will look red. `ra_verify.sh` keys off the summary line and the failure list.
4. No production file was edited by this card, and no test was weakened: the walkthrough keeps the
   same number of checks (172) and the two rewritten assertions are stricter than the stale one
   (three clauses instead of one phrase match).

---

## 7. This card's gate

```sh
bash tests/plan/ra_verify.sh
```

`tests/plan/ra_verify.sh` sets the Playwright environment itself, then runs: `ra_gate.sh`,
`run_host_tests.sh`, `test_source_invariants.sh`, the walkthrough (judging `168/172` and the exact
failure list), my independent `tests/plan/ra_spot.mjs`, and finally this report (a `PASS` row for
all 22 cases R1-1..R1-9, R2-1..R2-6, R3-1..R3-7 plus the `168/172` baseline). It exits 0 only if
every step is green; its measured output is pasted at the end of the run that closed the card:

```
RA VERIFY: PASSED - ra_gate green, host + source guards green (33/33 each),
            walkthrough 168/172 with only the 4 known failures, independent
            spot-checks held, and RA_report.md carries a verdict per case.
```

Exit code: **0**.
