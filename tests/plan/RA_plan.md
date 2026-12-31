# RA_plan.md — Phase A: orientation & work zero (card `pa`, requirements R1–R3)

Tester: `pa`. Developer of the fix: card `ta`. This plan and the gate
`tests/plan/ra_gate.sh` are the definition of done for the orientation work.
The gate FAILS on the current (buggy) code with every defect named, and must
exit 0 once `ta`'s fix is in. No production code is written by this card.

Run the gate:

```sh
bash tests/plan/ra_gate.sh        # exits 1 today, must exit 0 after the fix
sh tests/run_host_tests.sh        # host regression suite: 33 guards, must stay green
```

The gate is offline: part 1 is deterministic source checks (python3), part 2
drives the real page in headless Chromium with `/api/*` mocked (the pattern
of `scripts/test_wizard_flow.mjs`), serving `main/index.html` and the real
`pcb-test-gen/top.nc`. It sets `PLAYWRIGHT_BROWSERS_PATH` and
`PLAYWRIGHT_MODULE` itself (both under `/workspace/.tools`).

---

## 1. Baseline (recorded so `ta` can prove no new failures)

Verified at the time of writing this plan, on the unmodified tree:

- `sh tests/run_host_tests.sh` → **green, 33 guards, 0 failed**.
- `PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers
  PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs node scripts/test_wizard_flow.mjs`
  → **168/172 page checks passed**, 4 known pre-existing failures:
  1. `change bit shows the diameter the CAM assumed`
  2. `the halt dialog is anchored at the bottom so it cannot hide the canvas`
  3. `heightmap: probe carries centre and size`
  4. `heightmap: area comes from the copper layer and fits inside it`

`ta`'s fix must keep `tests/run_host_tests.sh` green and must not add wizard-flow
failures beyond these 4 (the walkthrough walks the same pages this gate touches;
an orientation fix that breaks a step chip or a footer state shows up there).

---

## 2. The convention being enforced (one sentence)

**X right, +Y away from the operator, far row at the top, work zero (WCS 0,0)
at the board corner nearest the operator on the left (front-left / bottom-left
of every depiction).** All four views — origin map, board view, jog pad,
heightmap matrix — must agree on it, and it must agree with the all-positive-Y
G-code (`pcb-test-gen/top.nc`, Y 1.1534..61.4066 mm) and the CAM flip mirror.

---

## 3. R1 — zero at the front-left corner, +Y away

Defects in the current code:

- `main/index.html:3859` — Set-WCS text: "Jog to the **back-left** corner of
  the board (farthest from you, on the left)".
- `main/index.html:515-534` — origin map template: crosshair drawn at the
  BACK-left corner of the PCB rect, axes labelled `+X` and `−Y` (−Y toward
  the operator); caption "Back-left = farthest from you".
- `main/index.html:2644-2651` and `:2848-2855` — both board-view renderers:
  overlay comment "the far-left corner" and the origin shift anchored at
  `marks.board.maxy - marks.wcs.y` (the far edge).
- `main/index.html:2547-2551` / `:2754-2755` (and the overlay copy at
  `:2969-2974`) — board-view mapping: "work Y grows down the screen", i.e.
  +Y toward the operator — the opposite of the jog pad / heightmap convention.

Test cases (gate assertion IDs in brackets):

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R1-1 | grep the whole `main/index.html` for the stale convention words | No `back-left` / `back left` / `farthest` anywhere (Set-WCS text, origin-map comment, origin-map caption) | part 1 `R1` "no longer says back-left / farthest anywhere" — today FAILs, quoting lines 515, 534, 3859 |
| R1-2 | Extract the `wizXYStep` step text (string literals) | It puts the zero at the **front-left / near-left** corner — the corner closest to the operator, on the left — matching regex `(front\|near)[ -]*left` | part 1 — today FAILs (text says back-left/farthest) |
| R1-3 | Same step text | Keeps "+X runs to the right" and "+Y runs away from you" (no regression) | part 1 — passes today, must keep passing |
| R1-4 | Origin map SVG as rendered by the page (`originMapSVG()` on the mocked page): locate the PCB rect (`#16324d`), the green WCS crosshair circle (`#3ddc84` stroke, inherited from its `<g>` allowed) and the yellow operator figure (`#ffd166`) | Operator figure drawn BELOW the board rect (near side); crosshair centre inside the board rect's left 35% and bottom 35% — i.e. at the NEAR-LEFT corner; today it sits at (126,85) = the FAR-left corner | part 2 "origin map puts the crosshair at the NEAR-LEFT corner" — today FAILs |
| R1-5 | Same SVG text labels | An axis is labelled `+Y` (the away direction); NO `−Y` label exists (the old drawing showed −Y toward the operator); `+X` label exists | part 2 — today FAILs on ±Y |
| R1-6 | Jog pad template `jogTemplateHTML` (source) and the live Move page (clicks through the mock) | ↑ jogs `y|+1`, → jogs `x|+1`, ↓ `y|-1`, ← `x|-1`; clicking ↑ on the Move page sends `axis=y&d=1.000` to `/api/jog`, clicking → sends `axis=x&d=1.000` | part 1 (source) + part 2 (template + real clicks) — passes today, must keep passing (the jog pad is already right; it is the reference the other views must match) |
| R1-7 | `pcb-test-gen/top.nc` parsed as G-code | All Y coordinates positive; Y range 1.1534..61.4066 mm (±0.001); copper extent fits the machine travel from the corner (max X < 250, max Y < 150 mm — bed is 300×180) so "zeroing at the corner leaves the copper inside travel" | part 1 — passes today (pins the reference; if CAM regenerates the board differently the gate says so) |
| R1-8 | `main/index.html` board-view overlays | The "far-left corner" comment is gone AND the origin shift no longer anchors at `marks.board.maxy - marks.wcs.y` (the near-left convention anchors the maxy edge away from the origin) | part 1 — today FAILs, quoting lines 2644, 2848, 2647, 2851 |
| R1-9 | Board view rendered on the mocked page with the REAL `pcb-test-gen/top.nc` through the page's own `parseToolpath` + `repaintCanvas`, in BOTH renderers (`canvas.__paintNew` set and unset), with the real wizard-preview marks shape `{wcs:{x:0,y:0}, pos:{mx:0,my:0,x:0,y:0}, board:null, noBoardRect:true}` | The green WCS crosshair is drawn; copper pixels exist; copper centroid is RIGHT of the crosshair (+X) and ABOVE it (+Y away = up the screen); the crosshair itself sits in the bottom 45% (near side) and left 45% of the view (origin near-left). Today the copper renders BELOW the crosshair (Y grows down the screen) and the crosshair sits at the top | part 2, per renderer — today FAILs on "copper extends AWAY" and "origin sits at the NEAR side" for both renderers |

R1 acceptance mapping: *depicted corner* (R1-4/5/9) + *step text* (R1-2/3) +
*jog pad* (R1-6) + *positive-Y G-code* (R1-7) all agree; *zeroing there leaves
copper inside travel* (R1-7 extent check).

---

## 4. R2 — flip guidance names the real mirror axis

Facts the fix must agree with (references the gate pins, they pass today):

- CAM: `pcb-toolpath-helper/flatcam_gen.py:128` — `mirror bottom -axis X -box
  profile`, comment at :126 "Bottom copper is machined after the board is
  flipped about X". FlatCAM's axis naming: `mirror ... -axis X` mirrors about
  the X axis, which **flips the Y coordinates about the outline bounding box**
  (`pcb-toolpath-helper/README.md:87-88`, `:92` "mirrored in X").
- Docs: `docs/pcb-wizard.md:30` — "bottom.nc … (mirrored in X)".
- CAM OUTPUT check: the gate imports `flatcam_gen`, calls `tcl_script()` for a
  two-sided project with an outline, and asserts the generated Tcl carries
  `mirror bottom -axis X` — the axis is taken from the CAM's own output, not
  from prose.

Defect in the current code: `main/index.html:4259` — the flip step says the
bottom file is "mirrored in Y, so the origin corner moves to the **opposite
side in Y**".

Corner-movement derivation (this is what "derived from the actual flip axis and
checked against CAM output, not prose" means — `ta`, implement the text to
match this):

1. The mirror axis is X (CAM output above): the bottom file's Y coordinates
   are flipped about the outline, X stays.
2. The board is turned over about an X-parallel edge and re-clamped on the
   same registration pins, i.e. back into the same envelope
   (`main/index.html:4800`: "the flipped board sits on the same pins"). That
   maps a material point `(x, y)` to `(x, H−y)`.
3. The mirrored file places the same feature at `(x, H−y)` too — the mirror
   cancels the flip. The bottom file's origin therefore lands on the SAME
   front-left corner the top side used: **zero X/Y at the same front-left
   corner on both sides**; the mirror is already baked into `bottom.nc`.
4. Hence the current sentence is not just mis-named, it is wrong guidance:
   "the origin corner moves to the opposite side in Y" tells the operator to
   zero at the far-left corner, which would offset the whole bottom cut by the
   board height.

Test cases:

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R2-1 | `flatcam_gen.py` | Contains `mirror bottom -axis X` and the comment "flipped about X" (reference pin) | part 1 — passes today |
| R2-2 | `docs/pcb-wizard.md` | Contains "(mirrored in X)" (reference pin) | part 1 — passes today |
| R2-3 | `wizFlipStep` text (string literals) | No Y-mirror claim: none of `mirrored in Y`, `mirrored about Y`, `flipped about Y`, `opposite side in Y`, `-axis Y` | part 1 — today FAILs, quoting line 4259 |
| R2-4 | Same text | Names the X mirror axis: matches `mirror…X` within one clause, or `X-mirror(ed)`, or `-axis X` (the docs'/CAM's own naming) | part 1 — today FAILs |
| R2-5 | Same text, the sentence containing "corner" | A corner instruction exists; it claims no sideways (X) movement (an X-axis mirror never moves the corner left/right); it is about the actual mirror axis — mentions Y, or "same"/"front-left"/"does not move" | part 1 — passes today only in the weak sense (it does mention Y); after R2-3 forces a rewrite it steers the new sentence to the derivation above |
| R2-6 | Generated FlatCAM Tcl from `flatcam_gen.tcl_script()` | The mirror line is `mirror bottom -axis X` (CAM output, not prose) | part 1 — passes today |

R2 acceptance mapping: *flip text agrees with CAM + docs* = R2-3 + R2-4 (UI
names X, the axis CAM/docs name) cross-checked by R2-6 (the CAM output really
mirrors about X), with R2-5 forcing the corner sentence to follow from that
axis instead of prose.

---

## 5. R3 — one orientation convention everywhere (no regressions)

The four views must render an asymmetric board identically-oriented. The test
board is `pcb-test-gen` (copper X 3.65..76.15, Y 1.15..61.41 mm — wider than
tall, copper centroid right-of-centre, so a transpose or a Y-flip is visible).

Test cases:

| # | Input / setup | Expected result | Gate assertion |
|---|---|---|---|
| R3-1 | Origin map (R1-4/5) | near-left origin, +Y away | part 2 — today FAILs |
| R3-2 | Board view, both renderers, real top.nc (R1-9) | origin near-left, copper up-and-right of it | part 2 — today FAILs |
| R3-3 | Jog pad (R1-6) | ↑=+Y, →=+X | part 1+2 — passes today |
| R3-4 | Heightmap DOM matrix: set `HM = {state:'ready', n:3, z:[0,1,2,10,11,12,20,21,22]}` (z[ix·n+iy], ix=X column, iy=Y row), call `hmRender()`, read `#hmmatrix` cells | Top row = FAR side: top-left `+2.00` (far-left, iy=n−1), top-right `+22.00`; bottom row = near side: bottom-left `+0.00` (origin side), bottom-right `+20.00`. A transposed or vertically flipped matrix swaps these values | part 2 — passes today (pins the :5880 fix) |
| R3-5 | Heightmap probe canvas: asymmetric map `z=[0,55,110,165]`, n=2 served via the mocked `/api/heightmap`, call the page's `wizHmPaint()`, sample the four cell centres | Far row at the top: top-left teal (z=55), top-right red (z=165), bottom-left blue (z=0), bottom-right yellow-green (z=110). The four colours are spread so a flipped/transposed map cannot pass by luck | part 2 — passes today (pins the :4321 fix) |
| R3-6 | Source pins | `n - 1 - iy` (far-row-at-top canvas mapping, :4321) and `z[ix * hm.n + iy]` (matrix stride, :5880) still present | part 1 — passes today |
| R3-7 | Page boots on the mocked server | No uncaught page errors during boot | part 2 — passes today |

---

## 6. Contract for the developer (card `ta`)

The gate reads the fix through these contracts — stay inside them:

1. **Origin map (`tpl-originmap`, index.html:504-535).** Keep the structure the
   gate parses: the PCB rectangle keeps `fill="#16324d"`, the WCS crosshair
   stays a circle stroked `#3ddc84` (on the element or its `<g>`), the
   operator figure stays a circle filled `#ffd166` drawn below the board rect.
   Move the crosshair to the board rect's near-left (bottom-left) corner, draw
   the away axis pointing UP labelled `+Y`, the right axis labelled `+X`, no
   `−Y` label. Update the comment and caption; the words "back-left" and
   "farthest" must disappear from the file entirely.
2. **Set-WCS text (`wizXYStep`, :3857).** "front-left" (or "near-left") +
   "closest to you" style wording; keep "+X … right" and "+Y … away".
3. **Board view.** Flip the Y mapping in BOTH renderers (`paintLayers` :2506,
   `paintNewBoard` :2710) and in the overlay copy (`nvPaint` frame, :2969) so
   work Y grows UP the screen; re-anchor the overlay shift at the near-left
   corner (`marks.board.miny - marks.wcs.y`, or drop the shift — the gate only
   forbids the old `maxy` anchor and the "far-left" wording). The head/target
   overlay must use the same mapping as its board canvas or it will float off
   the board.
4. **Flip text (`wizFlipStep`, :4255).** Name the mirror axis X as CAM and the
   docs do ("mirrored in X" / "flipped about X" / "-axis X" all acceptable),
   and state the corner consequence derived in §4: the mirrored file's origin
   lands on the SAME front-left corner — zero X/Y there. Forbidden phrases:
   "mirrored in Y", "opposite side in Y" (and any Y-axis mirror claim).
5. **Do not touch** the jog pad (:3316), `wizHmPaint` (:4321) or `hmAt`/
   `hmRender` (:5880) orientation — they are already right and the gate pins
   them; regressing any of them fails R3.
6. Out of scope but noted for the lead: the job-trace canvas (`:4449`, Run
   page) also maps work Y down the screen, and `scripts/test_wizard_flow.mjs:333`
   carries a stale fixture comment "the CAM mirrors the bottom copper in Y".
   Neither is one of R3's four views; changing them is `ta`'s/lead's call.

---

## 7. Gate behaviour (verified both ways)

- Current code: `bash tests/plan/ra_gate.sh` → exit **1**; 5 source + 7 browser
  assertions FAIL, each naming the requirement and the defect with line numbers
  (e.g. "R1 … line 3859: 'Jog to the back-left corner …'", "R2 … still claims:
  mirrored in Y (line 4259), opposite side in Y (line 4259)"). No crashes, no
  missing-tool failures: the script pre-checks `node`, the playwright shim and
  the browsers dir and exits 2 with a clear message only if the environment
  itself is broken.
- Simulated fix (crosshair near-left, +Y up, both board renderers flipped,
  flip text renamed to X with the same-corner sentence): the same script exits
  **0** — every assertion passes. This was run end-to-end against a scratch copy
  of the tree before the plan was written.
- Scratch files: the gate writes its node harness to
  `tests/plan/.ra_gate.XXXXXX` and removes it on exit; nothing else is created.