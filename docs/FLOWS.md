# UI ↔ firmware flows (what runs, in which lane, and the G-code)

Every action on the page ends up in one of four lanes. Which lane matters: the G-code
lane is queued and executed by the parser in order; the realtime lane acts **inside**
a move; the plugin lane moves the machine itself; the HTTP lane must never move.

```mermaid
flowchart LR
  subgraph UI["Browser (main/index.html)"]
    A[click / wizard step] --> B["api() / cmdLine() / rt()"]
    P[poll every 700 ms] -.->|GET /api/poll| S
  end

  subgraph HTTP["ESP32 HTTP task (core 0)"]
    B -->|"POST /api/command, GET /api/zero, /api/jog"| C1[handler]
    B -->|"POST /api/heightmap?action=probe"| C2[handler]
    B -->|"POST /api/seq?name=…"| C4[ui_seq handler:<br/>intent only]
    B -->|"GET /api/realtime?c=XX"| C3[handler]
    C1 -->|grbl.enqueue_gcode| Q[(parser input ring)]
    C2 -->|"enqueue M102 / M104"| Q
    C3 -->|protocol_enqueue_realtime_command| RT[(realtime path)]
    C2 -->|"action=load"| HM[(heightmap struct<br/>HTTP task!)]
  end

  subgraph GRBL["grbl task (core 1)"]
    Q --> G[parser + state machine]
    G -->|mc_line| PL[planner]
    G -->|M102| HMP[heightmap plugin:<br/>mc_line + mc_probe_cycle]
    RT --> G
    C4 -.->|"starts a sequence"| QS[(ui_seq: name + params)]
    QS -->|"one line / 100 ms, only when idle"| G
  end

  PL --> ST[steppers] 
  HMP --> PL
  S[snapshot 10 Hz] --> P
```

## Contract

**The page sends intent + data. The firmware owns every G-code.** Sequences live in
`main/ui_seq.c`, run one line per 100 ms tick in the grbl task, only while the machine is
idle, and are cancelled by an alarm. `POST /api/seq?name=…` starts one; `/api/poll` reports
`seq:{name,step,total}` so the page can wait.

## Per action

| Action (UI) | Request | Firmware sequerence → G-code |
|---|---|---|
| Home | `POST /api/command` `$H` (manual button) | `$H` |
| Zero XY / Z / A | `GET /api/zero?axis=…` | `G10 L20 P1 X0 Y0` / `Z0` / `A0` |
| Jog | `GET /api/jog` | `$J=G91 <AXIS><d> F<feed>` |
| Feed hold / resume / reset | `GET /api/realtime?c=…` | `0x21` / `0x7E` / `0x18` |
| **Change-bit lift** | `POST /api/seq?name=bit.lift&mm=5` | `G90 G53 G0 Z<min(mz+5,home)> F300` |
| **Probe Z0** | `POST /api/seq?name=probe.z&feed` | `G91 G38.3 Z-6.000 F<feed>` (`UI_PROBE_SEARCH_MM`) → `G90` → `G10 L20 P1 Z0` (contact only) → `G90 G53 G0 Z<Z0+2> F300` (contact) **or** `G91 G0 Z6.000 F300` (a miss returns the head) → `G90` |
| **Clearance** | `POST /api/seq?name=clearance` | `G90 G53 G0 Z<Z0+2> F300` — or nothing when already clear |
| **Trace** | `POST /api/seq?name=trace&x0&y0&x1&y1` | `G90 G1 X… Y… F1500` ×6 — **never Z** |
| **Return to WCS** | `POST /api/seq?name=wcs.return&x&y[&z]` | `$HZ` (or `$H`) → `G90 G53 G0 X… Y…` → `G10 L20 P1 X0 Y0` → `G10 L20 P1 Z…` → `G90 G1 Z5.000 F200` |
| **Job finished tune** | `POST /api/seq?name=tune` | `M300 S1046 P200`, `M300 S1568 P260` |
| Heightmap probe | `POST /api/heightmap?action=probe&x&y&size` | `M102` → plugin: `mc_line` traverse + `mc_probe_cycle` per point |
| Heightmap clear / load | `POST /api/heightmap?action=clear|load` | `M104` / *(load still runs in the HTTP task — open)* |
| Job start/pause/resume/stop | `/api/job` | `$F=<path>` / `0x21` / `0x81`+`0xA3` / `0x21`+`0x18` |
| Job end park (firmware) | — | `G90` `G91G0Z5` `G90` `G53G0X…Y…` |

Manual single commands still come from the page: `$H`, `M3/M5/M8/M9`, `$X`, `$$`, `$<n>=<v>`,
and the console. Next step if you want it: `/api/spindle`, `/api/settings` so even those are
named actions.

## Bugs found, and their state

| # | severity | bug | state |
|---|---|---|---|
| 1 | critical | probe target 1 mm below Z0 → a miss buries the bit | **fixed** (0.1 mm + start-relative bound) |
| 2 | critical | trace lifted Z and never restored it | **fixed** (no Z in the trace at all) |
| 3 | critical | the page built the G-code: two movers per action, untestable | **fixed** (ui_seq.c owns them) |
| 4 | high | page retried motion on a slow/refused answer → a move could run twice | **fixed** (no retry; the sequence is the retry boundary) |
| 5 | high | `/api/zero`, `/api/jog`, `/api/home`, `/api/realtime` move the machine on a GET | open |
| 6 | medium | map load mutates the heightmap in the HTTP task | open |
| 7 | medium | trace zeroes X/Y before the travel check | open |
| 8 | low | `G90` sent after a failed probe while in Alarm → `error:9` | open |
