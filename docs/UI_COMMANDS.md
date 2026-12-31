# UI commands → backend → G-code (generated)

Produced by `scripts/test_all_pages.mjs`: every page, every control that does something,
the request it makes and the G-code the firmware runs for it. The controller is a model
(`scripts/lib/mock-controller.mjs`); no machine is involved.

## main

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Dismiss | `POST /api/setup?done=1` | — | — |
| ⚙Settingsmachine · WiFi · OTA | `GET /api/log?cfg=1&_=1797755334605` | — | — |
| Return to WCSno origin saved | — | — | Return to WCS: No work origin is saved yet, so there is nowhere to return to. The origin is stored when  |

## move

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Home | `POST /api/command` | `$H` | — |
| Zero XY | `GET /api/zero?axis=xy&_=1797755341009` | — | — |
| Zero Z | `GET /api/zero?axis=z&_=1797755342516` | — | — |
| Feed hold | `GET /api/realtime?c=21&_=1797755344024` | — | — |
| Resume | `GET /api/realtime?c=7e&_=1797755345531` | — | — |
| M3 1000 | `POST /api/command` | `M3 S1000` | — |
| M5 | `POST /api/command` | `M5` | — |
| Flood | `POST /api/command` | `M8` | — |
| Off | `POST /api/command` | `M9` | — |

## wizards

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| PCB | `GET /api/toolchange?_=1797755362468` | — | — |
| Flatten | — | — | Flatten wizard: There is no separate flatten wizard yet: flattening is a step inside the PCB job (and the  |
| Simple job | — | — | Simple job: The simple job wizard (stream a file with no project) is not built yet. The PCB wizard run |
| Heightmap | `GET /api/heightmap?_=1797755366999` | — | — |

## wizard-pcb

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Cancel | — | — | Cancel the wizard: Cancel the PCB wizard? The machine, if it is moving, is stopped with a soft reset (it los |
| Zero XY & trace | `GET /api/zero?axis=xy&_=1797755374886`<br>`POST /api/files?path=%2Fwcs.json`<br>`GET /api/settings?_=1797755375492`<br>`GET /api/settings?_=1797755375492` | — | Trace: The travel is 300.0 × 180.0 mm and starts at the origin you set (machine X -2.0, Y -2.0).  |
| Probe Z | `POST /api/seq?name=probe.z&feed=50` | `G91 G38.3 Z-6.000 F50`<br>`G90`<br>`G91 G0 Z6.000 F300`<br>`G90` | — |

## heightmap

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Probe | `POST /api/heightmap?action=probe`<br>`GET /api/heightmap?_=1797755378960` | `M102      ; heightmap plugin: traverse + probe per grid point` | — |
| Clear | `POST /api/heightmap?action=clear`<br>`GET /api/heightmap?_=1797755380266` | `M104` | — |
| Refresh | `GET /api/heightmap?_=1797755381271` | — | — |

## files

_no control on this page sends a command_

## motors

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Save motors | `POST /api/axes?mask=7` | — | — |
| Done | `GET /api/log?cfg=1&_=1797755391019` | — | — |

## settings-machine

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Save motors | `POST /api/axes?mask=7` | — | — |
| Save mode | `POST /api/command`<br>`GET /api/toolchange?_=1797755394392` | `$341=1` | — |
| Set park here (G30.1) | `POST /api/command`<br>`GET /api/toolchange?_=1797755395897` | `G30.1` | — |
| Go to park | `POST /api/command`<br>`POST /api/command` | `G90 G53 G0 Z-80.958 F300`<br>`G90 G53 G0 X-169.449 Y-87.314 F800` | — |
| Save behaviour | `POST /api/command`<br>`GET /api/toolchange?_=1797755398910` | `$346=3` | — |
| Save $3 | `POST /api/command` | `$3=15` | — |
| Test X +1 mm | `GET /api/jog?axis=x&d=1&feed=300&_=1797755421490` | `$J=G91 X1 F300` | — |
| Test Y +1 mm | `GET /api/jog?axis=y&d=1&feed=300&_=1797755422996` | `$J=G91 Y1 F300` | — |
| Test Z +1 mm | `GET /api/jog?axis=z&d=1&feed=300&_=1797755424501` | `$J=G91 Z1 F300` | — |
| Test A +1 mm | `GET /api/jog?axis=a&d=1&feed=300&_=1797755426008` | `$J=G91 A1 F300` | — |
| Save $5 | `POST /api/command` | `$5=15` | — |
| Clear seen | `POST /api/limits/clear` | — | — |
| Monitor raw inputs (15 s) | `GET /api/pins/raw?_=1797755441068`<br>`GET /api/pins/raw?_=1797755441370`<br>`GET /api/pins/raw?_=1797755441673`<br>`GET /api/pins/raw?_=1797755441975` | — | — |
| ⓘ | `GET /api/pins/raw?_=1797755442579`<br>`GET /api/pins/raw?_=1797755442881`<br>`GET /api/pins/raw?_=1797755443183`<br>`GET /api/pins/raw?_=1797755443485` | — | — |
| ⓘ | `GET /api/pins/raw?_=1797755444089`<br>`GET /api/pins/raw?_=1797755444393`<br>`GET /api/pins/raw?_=1797755444696`<br>`GET /api/pins/raw?_=1797755444997` | — | — |
| ⓘ | `GET /api/pins/raw?_=1797755445602`<br>`GET /api/pins/raw?_=1797755445904`<br>`GET /api/pins/raw?_=1797755446207`<br>`GET /api/pins/raw?_=1797755446509` | — | — |
| Save flags | `POST /api/command`<br>`GET /api/pins/raw?_=1797755447113`<br>`POST /api/command`<br>`POST /api/command`<br>`GET /api/pins/raw?_=1797755447416`<br>`GET /api/pins/raw?_=1797755447719`<br>`GET /api/pins/raw?_=1797755448021` | `$21=1`<br>`$20=0`<br>`$22=1` | — |
| ⓘ | `GET /api/pins/raw?_=1797755448626`<br>`GET /api/pins/raw?_=1797755448927`<br>`GET /api/pins/raw?_=1797755449229`<br>`GET /api/pins/raw?_=1797755449530` | — | — |
| ⓘ | `GET /api/pins/raw?_=1797755450133`<br>`GET /api/pins/raw?_=1797755450435`<br>`GET /api/pins/raw?_=1797755450736`<br>`GET /api/pins/raw?_=1797755451038` | — | — |
| X → corner | `GET /api/pins/raw?_=1797755451642`<br>`GET /api/pins/raw?_=1797755451943`<br>`GET /api/pins/raw?_=1797755452245`<br>`GET /api/pins/raw?_=1797755452546` | — | — |
| Y → corner | `GET /api/pins/raw?_=1797755453151`<br>`GET /api/pins/raw?_=1797755453453`<br>`GET /api/pins/raw?_=1797755453754`<br>`GET /api/pins/raw?_=1797755454056` | — | — |
| Z → corner | `GET /api/pins/raw?_=1797755454661`<br>`GET /api/pins/raw?_=1797755454964`<br>`GET /api/pins/raw?_=1797755455266`<br>`GET /api/pins/raw?_=1797755455569` | — | — |
| Save homing | `POST /api/command`<br>`POST /api/command`<br>`POST /api/command`<br>`POST /api/command`<br>`GET /api/settings?_=1797755458599` | `$23=15`<br>`$27=1`<br>`$25=2000`<br>`$24=150` | — |
| Clear | `POST /api/alarm/clear` | — | — |
| Run test | `GET /api/jog?axis=x&d=100&feed=500&_=1797755462152` | `$J=G91 X100 F500` | — |

## machine-setup

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Cancel | — | — | Exit setup: Exit the setup wizard? Nothing on the controller changes - only the wizard closes. It kee |
| Skip | `GET /api/settings?_=1797755468530` | — | — |

## calibration

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Home ($H) | `POST /api/command`<br>`GET /api/jog?axis=x&d=-100&feed=500&_=1797755471981` | `$H`<br>`$J=G91 X-100 F500` | — |
| Cancel | — | — | Exit calibration: Exit the calibration wizard? Nothing on the controller changes - only the wizard closes. |

## settings-view

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Dump $$ to console | `POST /api/command` | `$$` | — |
| Back to Machine | `GET /api/settings?_=1797755478282`<br>`GET /api/toolchange?_=1797755478283` | — | — |

## console

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Hold | `GET /api/realtime?c=21&_=1797755481651` | — | — |
| Resume | `GET /api/realtime?c=7e&_=1797755483159` | — | — |
| Reset | `GET /api/realtime?c=18&_=1797755484666` | — | — |
| Unlock | `POST /api/command` | `$X` | — |
| POS | `GET /api/realtime?c=3f&_=1797755487680` | — | — |
| OFFS | `POST /api/command` | `$#` | — |
| GSTATE | `POST /api/command` | `$G` | — |
| SET | `POST /api/command` | `$$` | — |
| INFO | `POST /api/command` | `$I` | — |
| LIM? | `POST /api/command` | `$HSS` | — |

## settings

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| 🛠First-time setuplimits · probe · homin | `GET /api/settings?_=1797755504603` | — | — |
| ▤View settingsall current values | `GET /api/settings?_=1797755507628` | — | — |
| Backup setup | `GET /api/settings?_=1797755513673` | — | — |
| Copy debug bundle | `POST /api/log/bundle` | — | — |

## job

_no control on this page sends a command_

## machine-menu

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| ⚙All parameterssteps · rates · accel | `GET /api/settings?_=1797755529457`<br>`GET /api/toolchange?_=1797755529457` | — | — |
| ▤View settingscurrent values | `GET /api/settings?_=1797755530965` | — | — |

## firmware

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Rollback firmware | — | — | Firmware rollback: Roll back to the previous firmware slot? The controller reboots into the other slot. Noth |

## wizard-flat

_not built: lands on Home with a dialog_

## wizard-simple

_not built: lands on Home with a dialog_
