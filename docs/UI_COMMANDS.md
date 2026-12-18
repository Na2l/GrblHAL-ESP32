# UI commands → backend → G-code (generated)

Produced by `scripts/test_all_pages.mjs`: every page, every control that does something,
the request it makes and the G-code the firmware runs for it. The controller is a model
(`scripts/lib/mock-controller.mjs`); no machine is involved.

## main

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Dismiss | `POST /api/setup?done=1` | — | — |
| ⚙Settingsmachine · WiFi · OTA | `GET /api/log?cfg=1&_=1796768443985` | — | — |
| Return to WCSno origin saved | — | — | Return to WCS: No work origin is saved yet, so there is nowhere to return to. The origin is stored when  |

## move

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Home | `POST /api/command` | `$H` | — |
| Zero XY | `GET /api/zero?axis=xy&_=1796768450442` | — | — |
| Zero Z | `GET /api/zero?axis=z&_=1796768451952` | — | — |
| Feed hold | `GET /api/realtime?c=21&_=1796768453463` | — | — |
| Resume | `GET /api/realtime?c=7e&_=1796768454974` | — | — |
| M3 1000 | `POST /api/command` | `M3 S1000` | — |
| M5 | `POST /api/command` | `M5` | — |
| Flood | `POST /api/command` | `M8` | — |
| Off | `POST /api/command` | `M9` | — |

## wizards

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| PCB | `GET /api/toolchange?_=1796768471936` | — | — |
| Flatten | — | — | Flatten wizard: There is no separate flatten wizard yet: flattening is a step inside the PCB job (and the  |
| Simple job | — | — | Simple job: The simple job wizard (stream a file with no project) is not built yet. The PCB wizard run |
| Heightmap | `GET /api/heightmap?_=1796768476491` | — | — |

## wizard-pcb

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Cancel | — | — | Cancel the wizard: Cancel the PCB wizard? The machine, if it is moving, is stopped with a soft reset (it los |
| Zero XY & trace | `GET /api/zero?axis=xy&_=1796768491934`<br>`POST /api/files?path=%2Fwcs.json`<br>`GET /api/settings?_=1796768492545`<br>`GET /api/settings?_=1796768492549` | — | Trace: The travel is 300.0 × 180.0 mm and starts at the origin you set (machine X -2.0, Y -2.0).  |
| Probe Z | `POST /api/seq?name=probe.z&feed=50` | `G91 G38.3 Z-6.000 F50`<br>`G90`<br>`G91 G0 Z6.000 F300`<br>`G90` | — |

## heightmap

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Probe | `POST /api/heightmap?action=probe`<br>`GET /api/heightmap?_=1796768496025` | `M102      ; heightmap plugin: traverse + probe per grid point` | — |
| Clear | `POST /api/heightmap?action=clear`<br>`GET /api/heightmap?_=1796768497334` | `M104` | — |
| Refresh | `GET /api/heightmap?_=1796768498340` | — | — |

## files

_no control on this page sends a command_

## motors

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Save motors | `POST /api/axes?mask=7` | — | — |
| Done | `GET /api/log?cfg=1&_=1796768515683` | — | — |

## settings-machine

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Save motors | `POST /api/axes?mask=7` | — | — |
| Save mode | `POST /api/command`<br>`GET /api/toolchange?_=1796768519077` | `$341=1` | — |
| Set park here (G30.1) | `POST /api/command`<br>`GET /api/toolchange?_=1796768520583` | `G30.1` | — |
| Go to park | `POST /api/command`<br>`POST /api/command` | `G90 G53 G0 Z-80.958 F300`<br>`G90 G53 G0 X-169.449 Y-87.314 F800` | — |
| Save behaviour | `POST /api/command`<br>`GET /api/toolchange?_=1796768523600` | `$346=3` | — |
| Save $3 | `POST /api/command` | `$3=15` | — |
| Test X +1 mm | `GET /api/jog?axis=x&d=1&feed=300&_=1796768546232` | `$J=G91 X1 F300` | — |
| Test Y +1 mm | `GET /api/jog?axis=y&d=1&feed=300&_=1796768547740` | `$J=G91 Y1 F300` | — |
| Test Z +1 mm | `GET /api/jog?axis=z&d=1&feed=300&_=1796768549246` | `$J=G91 Z1 F300` | — |
| Test A +1 mm | `GET /api/jog?axis=a&d=1&feed=300&_=1796768550752` | `$J=G91 A1 F300` | — |
| Save $5 | `POST /api/command` | `$5=0` | — |
| Clear seen | `POST /api/limits/clear` | — | — |
| Monitor raw inputs (15 s) | `GET /api/pins/raw?_=1796768565843`<br>`GET /api/pins/raw?_=1796768566148`<br>`GET /api/pins/raw?_=1796768566452`<br>`GET /api/pins/raw?_=1796768566756` | — | — |
| ⓘ | `GET /api/pins/raw?_=1796768567368`<br>`GET /api/pins/raw?_=1796768567678`<br>`GET /api/pins/raw?_=1796768567983`<br>`GET /api/pins/raw?_=1796768568288` | — | — |
| ⓘ | `GET /api/pins/raw?_=1796768568904`<br>`GET /api/pins/raw?_=1796768569213`<br>`GET /api/pins/raw?_=1796768569519`<br>`GET /api/pins/raw?_=1796768569824` | — | — |
| ⓘ | `GET /api/pins/raw?_=1796768570430`<br>`GET /api/pins/raw?_=1796768570733`<br>`GET /api/pins/raw?_=1796768571035`<br>`GET /api/pins/raw?_=1796768571344` | — | — |
| Save flags | `POST /api/command`<br>`GET /api/pins/raw?_=1796768571950`<br>`POST /api/command`<br>`POST /api/command`<br>`GET /api/pins/raw?_=1796768572252`<br>`GET /api/pins/raw?_=1796768572555`<br>`GET /api/pins/raw?_=1796768572857` | `$21=1`<br>`$20=0`<br>`$22=1` | — |
| ⓘ | `GET /api/pins/raw?_=1796768573462`<br>`GET /api/pins/raw?_=1796768573765`<br>`GET /api/pins/raw?_=1796768574068`<br>`GET /api/pins/raw?_=1796768574371` | — | — |
| ⓘ | `GET /api/pins/raw?_=1796768574976`<br>`GET /api/pins/raw?_=1796768575278`<br>`GET /api/pins/raw?_=1796768575581`<br>`GET /api/pins/raw?_=1796768575885` | — | — |
| X home + | `GET /api/pins/raw?_=1796768576501`<br>`GET /api/pins/raw?_=1796768576809`<br>`GET /api/pins/raw?_=1796768577112`<br>`GET /api/pins/raw?_=1796768577415` | — | — |
| Y home + | `GET /api/pins/raw?_=1796768578021`<br>`GET /api/pins/raw?_=1796768578325`<br>`GET /api/pins/raw?_=1796768578630`<br>`GET /api/pins/raw?_=1796768578940` | — | — |
| Z home + | `GET /api/pins/raw?_=1796768579550`<br>`GET /api/pins/raw?_=1796768579855`<br>`GET /api/pins/raw?_=1796768580159`<br>`GET /api/pins/raw?_=1796768580468` | — | — |
| Save homing | `POST /api/command`<br>`POST /api/command`<br>`POST /api/command`<br>`POST /api/command`<br>`GET /api/settings?_=1796768583424` | `$23=15`<br>`$27=1`<br>`$25=2000`<br>`$24=150` | — |
| Clear | `POST /api/alarm/clear` | — | — |
| Run test | `GET /api/jog?axis=x&d=100&feed=500&_=1796768586976` | `$J=G91 X100 F500` | — |

## machine-setup

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Cancel | — | — | Exit setup: Exit the setup wizard? Nothing on the controller changes - only the wizard closes. It kee |
| Skip | `GET /api/settings?_=1796768593364` | — | — |

## calibration

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Home ($H) | `POST /api/command`<br>`GET /api/jog?axis=x&d=-100&feed=500&_=1796768596858` | `$H`<br>`$J=G91 X-100 F500` | — |
| Cancel | — | — | Exit calibration: Exit the calibration wizard? Nothing on the controller changes - only the wizard closes. |

## settings-view

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Dump $$ to console | `POST /api/command` | `$$` | — |
| Back to Machine | `GET /api/settings?_=1796768603139`<br>`GET /api/toolchange?_=1796768603139` | — | — |

## console

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Hold | `GET /api/realtime?c=21&_=1796768606518` | — | — |
| Resume | `GET /api/realtime?c=7e&_=1796768608027` | — | — |
| Reset | `GET /api/realtime?c=18&_=1796768609539` | — | — |
| Unlock | `POST /api/command` | `$X` | — |
| POS | `GET /api/realtime?c=3f&_=1796768612558` | — | — |
| OFFS | `POST /api/command` | `$#` | — |
| GSTATE | `POST /api/command` | `$G` | — |
| SET | `POST /api/command` | `$$` | — |
| INFO | `POST /api/command` | `$I` | — |
| LIM? | `POST /api/command` | `$HSS` | — |

## settings

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| 🛠First-time setuplimits · probe · homin | `GET /api/settings?_=1796768629501` | — | — |
| ▤View settingsall current values | `GET /api/settings?_=1796768632538` | — | — |
| Backup setup | `GET /api/settings?_=1796768638621` | — | — |
| Copy debug bundle | `POST /api/log/bundle` | — | — |

## job

_no control on this page sends a command_

## machine-menu

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| ⚙All parameterssteps · rates · accel | `GET /api/settings?_=1796768654422`<br>`GET /api/toolchange?_=1796768654422` | — | — |
| ▤View settingscurrent values | `GET /api/settings?_=1796768655937` | — | — |

## firmware

| control | request | G-code | dialog (why it stopped) |
|---|---|---|---|
| Rollback firmware | — | — | Firmware rollback: Roll back to the previous firmware slot? The controller reboots into the other slot. Noth |

## wizard-flat

_not built: lands on Home with a dialog_

## wizard-simple

_not built: lands on Home with a dialog_
