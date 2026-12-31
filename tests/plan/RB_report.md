# RB_report.md — independent verification of Phase B (heightmap correctness & safety, R4–R8)

Tester: card `vb`. Plan + contract: `tests/plan/RB_plan.md` and `tests/plan/rb_gate.sh` (card `pb`,
untouched by this card). Fix under test: card `tb` (`main/heightmap_math.{h,c}`, `main/heightmap.{h,c}`,
`main/heightmap_plugin.c`, `main/my_machine.h`, `main/ui.c`, `main/index.html` `hmRunNote`,
`main/grbl/motion_control.c`, `tests/run_host_tests.sh`). This card owns test code and reports only:
**no production file was modified** — `main/*.c`, `main/*.h`, `main/index.html`, `docs/` and the contract
(`rb_gate.sh` / `RB_plan.md`) are untouched by this card. The one side effect worth naming is in §5.

**Verdict: R4 PASS, R5 PASS, R6 PASS, R7 PASS, R8 PASS.** The gate `bash tests/plan/rb_verify.sh` exits 0
(§6), the host suite is green with the two new seam tests wired in (§1), the page sweep is 18/18 (§4), and
the new walkthrough baseline is **168/172 page checks passed** with only the 4 pre-existing failures (§4).

Everything below was re-derived on my own tree, not taken from the gate's word: `rb_gate.sh` was run, but the
key numbers were also measured by `tests/plan/rb_spot.mjs` (my own mocked controller with a **different grid
size and z spread** than the gate's, my own host C harnesses on a **different seed plane/geometry** than
`tests/test_rb_*.c`, and my own source pins), and by direct source reads (§2). 71 independent observations,
0 contradictions.

---

## 1. What I ran (steps 1–3), verbatim tails

```sh
bash tests/plan/rb_gate.sh
sh tests/run_host_tests.sh
sh tests/test_source_invariants.sh
```

`bash tests/plan/rb_gate.sh` → **exit 0** (source checks all passed; both seam tests compile and every
assertion passes; the R4 browser checks pass; the host suite stays green):

```
== rb_gate part 4: the host regression suite must stay green ==
PASS  [suite] sh tests/run_host_tests.sh is green (host tests + source guards)

RB GATE: PASSED - R4..R8 hold on the current code
```

`sh tests/run_host_tests.sh` → **exit 0**, and the two Phase B seam tests ran inside it
(`test_rb_resume.c` cases A/B/C and `test_rb_comp.c` decision/counter cases all print PASS):

```
GUARD ok    LG9 hmlog worst case 24 x 103 + 2 = 2474 B fits its 3,072 B handler buffer, and /api/log holds NO static JSON buffer: the handler streams via lg_log_stream (4 sends in the pure writer, 0 static in the handler)

GUARD 33 ok, 0 failed
```

`sh tests/test_source_invariants.sh` → **exit 0**:

```
GUARD ok    LG9 hmlog worst case 24 x 103 + 2 = 2474 B fits its 3,072 B handler buffer, and /api/log holds NO static JSON buffer: the handler streams via lg_log_stream (4 sends in the pure writer, 0 static in the handler)

GUARD 33 ok, 0 failed
```

---

## 2. Independent re-derivation (my own numbers, not the gate's)

`tests/plan/rb_spot.mjs` — my own harness (its own mocked `/api/*`, its own C harnesses compiled against
`main/heightmap.c` + `main/heightmap_math.c`, its own brace-matching source pins; it does not import or call
`rb_gate.sh`). **Exit 0, 71 PASS / 0 FAIL** (R4:12, R5:5, R6:29, R7:21, R8:4).

**R4 — run-page note, my own grid + spread (never the gate's 3×3 / 12.34).** The page is served with
`/api/heightmap` mocked; the note `hmRunNote()` renders is read back:

```
READY n=4, z spread 7.35  -> "surface compensation: active (4x4 points, spread 7.35 mm)"
READY n=2, z spread 3.50  -> "surface compensation: active (2x2 points, spread 3.50 mm)"
no-map {"state":"empty"}  -> "surface compensation: off - no map, the job runs at the flat Z0."
probing (partial z)       -> "surface compensation: off - no map, the job runs at the flat Z0."
ready, all z null          -> "surface compensation: active (3x3 points, spread 0.00 mm)"  (no crash)
```

The grid size tracks `n` (4x4 for n=4, 2x2 for n=2 — not a constant), the spread is the real
`max(z)-min(z)` over the finite `z[]` (7.35, 3.50 — never 0.00), a ready map is never the off line, the
`empty`/`probing` states are the off line, and a `ready` reply with no finite z does not crash (defensive).
The phantom fields are gone: `grep -nE "hm\.nx|hm\.ny|hm\.spread" main/index.html` has exactly **one** hit,
line 4651, and it is the explanatory `//` comment naming the retired bug — no executable read.

**R5 — bench inject unreachable in production, never mid-job.**

```
shipping default (no -D) TU with #if HM_TEST_INJECT/#error  -> COMPILES (default is 0)
main/my_machine.h:96   #define HM_TEST_INJECT 0   (inside #ifndef HM_TEST_INJECT)
main/ui.c              no #define/#undef HM_TEST_INJECT
"inject" action        only inside the #if HM_TEST_INJECT region ui.c:1810-1848 (none outside)
inject handler idle guard  ui.c:1815-1816  if(state_get() != STATE_IDLE) return ui_ok(req, false, "machine not idle");
```

So with the shipping default the inject branch is compiled out (not compiled, not registered), and even in a
bench build (`-DHM_TEST_INJECT=1`) the handler refuses unless the machine is idle — the same guard the `load`
handler uses (ui.c:1796-1797).

**R6 — resume must not mix geometries (my own plane, not the seam tests' −90 / 10/20/5/5).** My harness seeds
a 3×3 plane `z = 10.0 + 0.3*ix − 0.1*iy`, geometry `x0=2, y0=3, dx=dy=4`, probes five points ix-major, then
`heightmap_fail()` (state Invalid, points kept). Observed:

```
resume with x0/y0/dx/dy each changed  -> Heightmap_Resume_Geometry every time;
                                          state stays Invalid; count stays 5; geometry 2/3/4/4 untouched
resume with the SAME geometry         -> Heightmap_Resume_Ok, state Probing, five points + geometry survive
resume x0 0.5 um off (within 1e-3 mm) -> Heightmap_Resume_Ok, state Probing   (the tolerance holds through the seam)
finish + heightmap_complete()         -> completes; bilinear offset = surface - ref_z, ref_z = centre z[1][1] = 10.2:
    offset(2,3)  = -0.200   (hand-derived: z(0,0)-10.2 = 10.0-10.2)
    offset(6,7)  =  0.000   (centre: z(1,1)-10.2)
    offset(10,11)= +0.200   (z(2,2)-10.2 = 10.4-10.2)
    offset(4,5)  = -0.100   (cell midpoint: bilinear 10.1-10.2)
heightmap_geometry_matches: exact true; 0.5 um true; 2 um false; NULL false
no map / fresh run count==0           -> Heightmap_Resume_NoMap both times; state stays Empty
```

The plugin wiring is pinned independently: `heightmap_plugin.c` calls `heightmap_resume_begin_ex(x0, y0, stepx,
stepy)` (:717), branches on `Heightmap_Resume_Geometry` (:721), and reports the operator message
`"HM: resume refused - the probe area changed since the stopped run; the stored map describes the old area,
re-probe from scratch"` (:722) — within 30 lines of the call, naming the resume and the refusal.

**R7 — compensation failures visible, not silent.** My harness drives `hm_comp_decide` and the counter:

```
hm_comp_decide(false, 0)        -> Hm_Comp_Skip_NaN      (lookup failed)
hm_comp_decide(true, NAN/+inf/-inf) -> Hm_Comp_Skip_NaN each
HM_COMP_LIMIT_MM == 5.0f
hm_comp_decide(true, ±5.0, 5.001)   -> Hm_Comp_Skip_Large each  (boundary is >=)
hm_comp_decide(true, 4.999, ±4.99, 0, 0.123) -> Hm_Comp_Apply each
counter: reset 0 -> note(Skip_NaN)+note(Skip_Large)+note(Apply) = 2 (Apply never counts)
         -> +2 more skips = 4 -> reset = 0;  heightmap_init() also zeroes it
```

The wiring is pinned independently: `hm_mc_line` decides through `hm_comp_decide` (:501) and records every
fail-open with `heightmap_skip_note` (:513); `heightmap_comp_reset()` calls `heightmap_skip_reset()` (:463) so
skips are per job; and the job verdict `ui_job_finished` reads `heightmap_skip_count()` (:274) and reports it —
`"JOB: compensation on %lu moves, %u skipped, %.4f..%.4f mm"` (:276-277), and when nothing applied but moves
were skipped, `"JOB: no compensation applied - %u moves ran uncorrected (implausible offsets)"` (:279-280).

**R8 — arcs route through the compensation hook.** My brace-matched `mc_arc` body (`main/grbl/motion_control.c`,
def at :229):

```
grbl.mc_line references in mc_arc body : 3   (the two calls + one explanatory comment)
segment call  :376  grbl.mc_line(position, pl_data)   -> through the hook
target  call  :382  grbl.mc_line(target,  pl_data)   -> through the hook
bare mc_line( inside mc_arc            : none (no unguarded direct call remains)
main/grbl/gcode.c entry points intact  : grbl.mc_arc = 1 (:4814), grbl.mc_line = 2 (:4781, :4796)
```

So a G2/G3 arc's every segment now dispatches through the installed `grbl.mc_line` hook and is compensated,
while G0/G1 still enter through `grbl.mc_line` and arcs still enter through `grbl.mc_arc`.

---

## 3. Verdict per case (RB_plan.md §2–§6)

### R4 — the run-page heightmap line shows real values

| # | Verdict | What I observed |
|---|---|---|
| R4-1 | PASS | `hm.nx`/`hm.ny`/`hm.spread` have no executable read in `main/index.html` — the only hit is the `//` comment at :4651 naming the retired bug (§2). rb_gate part 1 `R4` agrees. |
| R4-2 | PASS | mocked READY `n=4`, spread 7.35 → note shows `4x4` and `7.35`; a second READY `n=2`, spread 3.50 → `2x2` and `3.50`. Never `5x5`, never `0.00`, not the off line (§2). |
| R4-3 | PASS | mocked `{"ok":true,"state":"empty"}` → off line: contains `off` and `no map` (§2). |
| R4-4 | PASS | mocked `state:"probing"` with null z tails → off line (state ≠ ready) (§2). Defensive extra: a `ready` reply with all-null z does not crash (shows `3x3 … 0.00`). |

### R5 — bench inject unreachable in production, never mid-job

| # | Verdict | What I observed |
|---|---|---|
| R5-1 | PASS | `main/my_machine.h:96` is `#define HM_TEST_INJECT 0` inside `#ifndef HM_TEST_INJECT`; `main/ui.c` has no `#define`/`#undef HM_TEST_INJECT` (§2). |
| R5-2 | PASS | a host TU `#include "my_machine.h"` + `#if HM_TEST_INJECT / #error`, no external `-D`, **compiles** — the shipping default is 0, so the inject branch is not compiled/registered (§2). |
| R5-3 | PASS | the `"inject"` action appears only inside the `#if HM_TEST_INJECT` region `main/ui.c:1810-1848`; none outside (§2). |
| R5-4 | PASS | the region carries the idle guard `if(state_get() != STATE_IDLE) return ui_ok(req, false, "machine not idle");` at `main/ui.c:1815-1816`, mirroring `load` (:1796-1797) (§2). |

### R6 — resume must not mix geometries

| # | Verdict | What I observed |
|---|---|---|
| R6-1 | PASS | `heightmap_resume_begin_ex` with identical geometry → `Heightmap_Resume_Ok`, state Probing, the five points and stored geometry survive (§2, my plane 2/3/4/4). |
| R6-2 | PASS | the resumed grid completes and interpolates bilinearly to my hand-derived values: −0.200 at (2,3), 0.000 at the centre (6,7), +0.200 at (10,11), −0.100 at the cell midpoint (4,5) (§2). |
| R6-3 | PASS | each of x0/y0/dx/dy changed → `Heightmap_Resume_Geometry` every time; state stays Invalid; count stays 5; stored geometry untouched (§2). |
| R6-4 | PASS | `heightmap_geometry_matches`: exact true; 0.5 µm true (within 1e-3 mm); 2 µm false; NULL false (§2). |
| R6-5 | PASS | `heightmap_resume_begin_ex` with x0 0.5 µm off (within tolerance) → `Heightmap_Resume_Ok`, state Probing (§2). |
| R6-6 | PASS | no map at all, and a fresh run with count == 0 → `Heightmap_Resume_NoMap` both times; state stays Empty (§2). |
| R6-7 | PASS | `heightmap_plugin.c` calls `heightmap_resume_begin_ex` (:717), branches on `Heightmap_Resume_Geometry` (:721), and the refusal message naming the resume is at :722, within 30 lines of the call (§2). |

### R7 — compensation failures visible, not silent

| # | Verdict | What I observed |
|---|---|---|
| R7-1 | PASS | `hm_comp_decide(false, 0)` → `Hm_Comp_Skip_NaN` (§2). |
| R7-2 | PASS | `hm_comp_decide(true, NAN / +inf / −inf)` → `Hm_Comp_Skip_NaN` each (§2). |
| R7-3 | PASS | `hm_comp_decide(true, ±5.0, ±6.0, 5.001)` → `Hm_Comp_Skip_Large` each; the limit is `HM_COMP_LIMIT_MM == 5.0f`, boundary `>=` (§2). |
| R7-4 | PASS | `hm_comp_decide(true, ±4.99 / 0 / 0.123 / 4.999)` → `Hm_Comp_Apply` each (§2). |
| R7-5 | PASS | counter: reset 0 → note(Skip_NaN)+note(Skip_Large)+note(Apply) = 2 (Apply never counts) → +2 skips = 4 → reset = 0; `heightmap_init()` also zeroes it (§2). |
| R7-6 | PASS | `heightmap_plugin.c` references `hm_comp_decide` (:501) and `heightmap_skip_note` (:513); `heightmap_comp_reset()` calls `heightmap_skip_reset` (:463) (§2). |
| R7-7 | PASS | `ui_job_finished` references `heightmap_skip_count` (:274) and the verdict text contains "skipped"/"uncorrected" (:276-280) (§2). |

### R8 — (latent) arcs bypass compensation

| # | Verdict | What I observed |
|---|---|---|
| R8-1 | PASS | the `mc_arc` body references `grbl.mc_line` (3 references; the segment call :376 and the target call :382 both dispatch through the hook) (§2). |
| R8-2 | PASS | no bare `mc_line(` call remains inside `mc_arc` (every internal line call is `grbl.mc_line(...)`) (§2). |
| R8-3 | PASS | `main/grbl/gcode.c` still dispatches arcs through `grbl.mc_arc(` (1 hit, :4814) and lines through `grbl.mc_line(` (2 hits, :4781/:4796) (§2). |

No production defect was found in R4–R8: everything the plan expected now holds, and I found no contradicting
observation of my own (§2 is the evidence).

---

## 4. Page sweep, walkthrough, and the new baseline for later phases

**Page sweep** (`PLAYWRIGHT_BROWSERS_PATH=/workspace/.tools/browsers PLAYWRIGHT_MODULE=/workspace/.tools/pw.mjs
node scripts/test_all_pages.mjs`) → **exit 0**, no failures to triage:

```
18/18 pages walked, 72 actions captured → docs/UI_COMMANDS.md
OK
```

(`main`, `move`, `wizards`, `wizard-pcb`, `heightmap`, `files`, `motors`, `settings-machine`,
`machine-setup`, `calibration`, `settings-view`, `console`, `settings`, `job`, `machine-menu`, `firmware` all
walked; `wizard-flat` / `wizard-simple` are "not built (falls back to Home with a dialog)" by design. Because
there were no failures, no tb-area vs unrelated triage was needed.)

**Wizard walkthrough** (`node scripts/test_wizard_flow.mjs`) → **168/172 page checks passed**, exit code **1**
(by design: the 4 pre-existing failures remain), and the failure list is exactly the 4 known ones — **nothing
else failed**:

```
168/172 page checks passed
failed: change bit shows the diameter the CAM assumed, the halt dialog is anchored at the bottom so it cannot hide the canvas, heightmap: probe carries centre and size, heightmap: area comes from the copper layer and fits inside it
```

The 4 `FAIL` lines in full (all pre-existing, all named in RA_plan.md §1 / RB_plan.md §1, none touched by this
phase):

```
FAIL  change bit shows the diameter the CAM assumed
FAIL  the halt dialog is anchored at the bottom so it cannot hide the canvas
FAIL  heightmap: probe carries centre and size  (?action=probe&x=-5.000&y=5.000&sx=9.60&sy=9.60)
FAIL  heightmap: area comes from the copper layer and fits inside it  (?action=probe&x=-5.000&y=5.000&sx=9.60&sy=9.60)
```

**New baseline for later phases** (recorded here so the next card can diff against it):

- Walkthrough: **168/172 page checks passed**, exit code **1** (the 4 failures above remain; nothing else may
  fail). This is unchanged from the Phase A baseline — `tb`'s fix added no walkthrough failures.
- `tests/plan/rb_gate.sh`: exit 0 (source + seam + browser + suite all green).
- `tests/run_host_tests.sh`: exit 0, `GUARD 33 ok, 0 failed`, now including `tests/test_rb_resume.c` +
  `tests/test_rb_comp.c`.
- `tests/test_source_invariants.sh`: exit 0, `GUARD 33 ok, 0 failed`.
- `tests/plan/rb_spot.mjs`: exit 0, 71 independent observations (PASS lines).
- Page sweep `scripts/test_all_pages.mjs`: exit 0, 18/18 pages walked.

---

## 5. Notes for the lead (observations, nothing fixed here)

1. **The 4 walkthrough failures are still open** — they predate Phase B and are out of this card's scope
   (RB_plan.md §1 names them as the accepted baseline). The two `heightmap:` walkthrough failures are about the
   *probe area / centre* guidance on the wizard probe page, not about the run-page compensation note this phase
   fixed; they are unchanged by `tb`.
2. **`test_wizard_flow.mjs` exits 1 while the 4 known failures exist**, so any wrapper keying off its exit code
   looks red. `rb_verify.sh` keys off the `168/172` summary line and the exact failure list instead (§6).
3. **The page sweep regenerates `docs/UI_COMMANDS.md`** as its designed output ("72 actions captured →
   docs/UI_COMMANDS.md"). That file was already modified on the tree before I ran anything (it is part of `tb`'s
   uncommitted work); my instructed step-4 run rewrote it to content with the **same diff stat (43 insertions /
   43 deletions) as before**, i.e. no new change — I did not hand-edit any file under `docs/`. Flagging it so
   the lead is aware the sweep touches a docs file by design.
4. **The grbl submodule carries `tb`'s R8 change** (`main/grbl/motion_control.c`: the two `mc_arc` line calls now
   go through `grbl.mc_line`); `main/grbl` also shows modified `config.h` / `protocol.c` from other work. I did
   not commit anything and did not touch the submodule.
5. No production file was edited by this card, and no test was weakened: the walkthrough keeps the same 172
   checks, and my spot harness is stricter than the gate's in places (a second grid size for R4, a different
   seed plane for R6, and independent brace-matched wiring pins for R4-1/R6-7/R7-6/R7-7).

---

## 6. This card's gate

```sh
bash tests/plan/rb_verify.sh
```

`tests/plan/rb_verify.sh` sets the Playwright environment itself, then runs: `rb_gate.sh`,
`run_host_tests.sh` (and checks the R6/R7 seam tests actually ran), `test_source_invariants.sh`, the
walkthrough (judging `168/172` and the exact failure list), my independent `tests/plan/rb_spot.mjs`, and
finally this report (a `PASS` row for all 25 cases R4-1..R8-3 plus the `168/172` baseline). It exits 0 only if
every step is green; its measured output is pasted at the end of the run that closed the card:

```
RB VERIFY: PASSED - rb_gate green, host + source guards green (33/33 each),
            walkthrough 168/172 with only the 4 known failures, independent
            spot-checks held, and RB_report.md carries a verdict per case.
```

Exit code: **0**.