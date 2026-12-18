# Tool-change flow (one tool per phase)

The rule the wizard is built on: **one tool per file**, and **Z0 is re-probed for every tool** —
before the first cut, and after every bit change. The heightmap is measured once per board and
reused, because it lives in machine Z and describes the *surface*, not the tool.

## Per phase (copper / drills / profile, and the bottom side)

| # | what the machine does | what the operator does | what the page must say |
|---|---|---|---|
| 1 | job ends → parks: Z up, XY to the park corner, spindle off | — | "Finished" |
| 2 | **lifts Z to home** (`G53 G0 Z<home>`) | — | "Z is going home so you can reach the collet" |
| 3 | — | fits the tool the **file** asks for | "Fit T1 — Ø0.8 mm" (from that file, one tool) |
| 4 | — | **clips the probe lead to the new bit** (and ground to the copper) | "Clip on the bit. The probe badge must be dark now; lit = shorted or stuck." |
| 5 | — | jogs Z down over copper to ≤5 mm above the surface | "Jog to ≤5 mm above the copper, not over a gap" |
| 6 | probes (`G38.3`, 6 mm window), sets Z0, retracts | presses **Probe Z0** | probe state shown live next to the button |
| 7 | — | presses **Start** | Start stays **disabled until step 6 happened**; feed shows 100% |
| 8 | streams the file; the heightmap stays active | — | map state shown honestly |

## Hard rules

- **No `M6` in a file that the page runs.** This machine has no tool table (`N_TOOLS = 0`), and a
  tool change parks the parser — no probe can run while it is parked. Split multi-tool CAM output
  per tool instead. If a file does contain `M6`, the page must say so up front rather than let the
  operator discover it at the first pause.
- **The clip goes on at every bit change**, so the instruction has to be repeated on every phase
  page — the clip comes off with the old bit.
- **A job never starts without a probe for the tool in the collet.** That is the only thing that
  establishes the new tool's length.
- **The map is kept** across that probe (same board, same surface): the plugin's tool-changed hook
  sets the exception, and the page sends `M61 Tn` before probing so the exception is armed and the
  controller's tool id matches the collet.
- **Feed override starts at 100%** on a phase page. A leftover 300% on a drilling pass breaks bits.
- **No numbers from another file.** The job card may only show the line count of the file it is
  about; a finished `top.nc` must not read as "drills.nc finished at line 11907".

## Why not just send `M6` at the change-bit step?

It would park Z (good), run XY to G30 (pointless), then block the parser in `STATE_TOOL_CHANGE`
until an ack — and the very next thing the flow needs is a **probe**, which cannot execute while
the parser is parked. The page therefore owns the change-bit step: lift to home, prompt, probe,
then start. `M6` stays a property of a file that changes tools mid-run, which the wizard avoids by
design.
