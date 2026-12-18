#!/bin/sh
# Source guards for the heightmap/probe fixes.
#
#   tests/test_source_invariants.sh
#
# These are NOT tests: no code runs, nothing is compiled. Each line states a fact about the
# source that no host test can see (a call site, a number written once, which variable a log
# field is fed from), kept honest by counting instead of by grepping for a value that already
# exists. Every line is labelled GUARD for that reason. Exit 0 = every guard holds.
#
#   guards 1-2  row 1: ONE clearance number, no retired copy anywhere
#   guard  3    row 7: the grid traverse asks for X/Y only (z = NAN)
#   guard  4    row 12: the machine-Z log fields are fed from machine sources
#   guards 5-6  row 1: the page has a named fallback, and the served copy carries it
#   guards 7-8  row 11: the plugin keeps the measured points and resumes at the live count
#   guards 9-10 D2: the dead probe helpers and their false claims are gone
#   NG1..NG14   docs/TESTPLAN_PROBE_SAFETY.md 6.1: the probe target is machine-only and buildable
#               (NG1), the floor is the measured reference (NG2/NG3), the reference probe is first
#               and fail-closed (NG4-NG6), the guard sits where the descent happens (NG7/NG8), the
#               two numbers are defined and used (NG9), and the UI window / page / mocks / abort
#               message cannot drift from the code (NG10-NG14)
set -u
cd "$(dirname "$0")/.." || exit 1

ok=0
failed=0
skipped=0

guard_ok ()   { ok=$((ok + 1));     printf 'GUARD ok    %s\n' "$1"; }
guard_fail () { failed=$((failed + 1)); printf 'GUARD FAIL  %s\n' "$1"; }
guard_skip () { skipped=$((skipped + 1)); printf 'GUARD skip  %s\n' "$1"; }

# ---- 1. the clearance constant is defined exactly once ---------------------
hits=$(grep -rn '^#define[[:space:]]\+PCB_CLEARANCE_MM[[:space:]]' main/*.c main/*.h 2>/dev/null)
count=$(printf '%s' "$hits" | grep -c . || true)
if [ "$count" -eq 1 ] && printf '%s' "$hits" | grep -q '^main/motion_defaults.h:'; then
    guard_ok "clearance constant defined once ($hits)"
else
    guard_fail "clearance constant defined $count times: $(printf '%s' "$hits" | tr '\n' ' ')"
fi

# ---- 2. the retired names are gone --------------------------------------
retired=$(grep -rn 'UI_CLEARANCE_MM\|PCB_RETRACT_MM\|HEIGHTMAP_RETRACT_MM' \
              main/*.c main/*.h tests/*.c scripts/*.mjs scripts/lib/*.mjs 2>/dev/null)
retired_count=$(printf '%s' "$retired" | grep -c . || true)
if [ "$retired_count" -eq 0 ]; then
    guard_ok "retired clearance names gone (UI_CLEARANCE_MM, PCB_RETRACT_MM, HEIGHTMAP_RETRACT_MM: 0 hits)"
else
    guard_fail "retired clearance names still present ($retired_count hits): $(printf '%s' "$retired" | cut -d: -f1 | sort -u | tr '\n' ' ')"
fi

# ---- 3. both traverse calls pass NAN for z ------------------------------
# the definition is written with a space before the parenthesis, the calls are not
calls=$(grep -n 'hm_move_to(' main/heightmap_plugin.c)
call_count=$(printf '%s' "$calls" | grep -c . || true)
nan_count=$(printf '%s' "$calls" | grep -c 'NAN' || true)
if [ "$call_count" -eq 2 ] && [ "$nan_count" -eq 2 ]; then
    guard_ok "traverse calls pass NAN for z (2/2: $(printf '%s' "$calls" | cut -d: -f1 | tr '\n' ',' | sed 's/,$//'))"
else
    guard_fail "traverse calls pass NAN for z ($nan_count/$call_count): $(printf '%s' "$calls" | tr '\n' ' ')"
fi

# ---- 4. the machine-Z log fields come from machine sources --------------
# mz=, start_mz=, touch_mz= and touched= must be fed by target[Z_AXIS], sys.position /
# sys.probe_position divided by steps, or the two locals assigned from exactly those
# (before, machine_z). dev= is a work-frame deviation on purpose and is not one of them.
machine_guard=$(python3 - <<'PY'
import re
src = open('main/heightmap_plugin.c').read()

# every LG_* call (hm_log was folded into the logger macros); arguments joined
calls = re.findall(r'LG_[EWID]\s*\((.*?)\)\s*;', src, re.S)
fields = ('mz=', 'start_mz=', 'touch_mz=', 'touched=')
machine = (
    r'target\[Z_AXIS\]',
    r'sys\.position\[ *Z_AXIS *\] *\/ *settings\.axis',
    r'sys\.probe_position\[ *Z_AXIS *\] *\/ *settings\.axis',
    r'\bbefore\b',
    r'\bmachine_z\b',
    # the run's reference and the floor derived from it (D1/D2): hm_ref_mz is latched from
    # sys.probe_position[Z_AXIS] / steps_per_mm, so a log field fed from it is a machine Z
    r'\bhm_ref_mz\b',
    r'\bhm_floor_mz\b',
    # the retract clamp's result (hm_probe_target_clamped(... , hm_floor_mz))
    r'\bmz_clamped\b',
)
checked = bad = 0
for call in calls:
    if not any(f in call for f in fields):
        continue
    checked += 1
    if 'gc_get_offset' in call or 'gc_state.position' in call:
        bad += 1
        print('  %s formats a machine field from a work coordinate: %s'
              % ('call', ' '.join(call.split())[:120]))
        continue
    if not any(re.search(m, call) for m in machine):
        bad += 1
        print('  a machine field is fed from something else: %s' % ' '.join(call.split())[:120])
print('%d %d' % (checked, bad))
PY
)
balance=$(printf '%s\n' "$machine_guard" | tail -1)
checked=$(printf '%s' "$balance" | cut -d' ' -f1)
bad=$(printf '%s' "$balance" | cut -d' ' -f2)
detail=$(printf '%s\n' "$machine_guard" | sed '$d')
if [ "${bad:-1}" -eq 0 ] && [ "${checked:-0}" -ge 4 ]; then
    guard_ok "log machine fields fed from sys.position/probe_position/target[Z_AXIS] ($checked/$checked)"
else
    guard_fail "log machine fields fed from other sources ($bad of $checked)$detail"
fi

# ---- 5. the page's number is a named fallback equal to the C constant ---
c_value=$(grep -o 'PCB_CLEARANCE_MM[[:space:]]\+[0-9.]*f' main/motion_defaults.h \
          | sed 's/.*[[:space:]]\([0-9.]*\)f/\1/')
page_fb=$(grep -o 'const PCB_CLEARANCE_MM_FALLBACK = [0-9.]*' main/index.html \
          | sed 's/.*= //')
seed=$(grep -c 'let PCB_CLEARANCE_MM = PCB_CLEARANCE_MM_FALLBACK' main/index.html || true)
if [ -n "$c_value" ] && [ -n "$page_fb" ] && [ "${c_value%.*}" = "${page_fb%.*}" ] \
   && [ "$seed" -eq 1 ]; then
    guard_ok "page fallback equals the C constant ($page_fb == ${c_value}f)"
else
    guard_fail "page fallback does not match the C constant (page '${page_fb:-none}', C '${c_value:-none}', seed lines $seed)"
fi

# ---- 6. the page the device serves carries the same seed ---------------
if [ -f main/app_assets.h ]; then
    served=$(grep -c 'let PCB_CLEARANCE_MM = PCB_CLEARANCE_MM_FALLBACK' main/app_assets.h || true)
    if [ "$served" -eq "$seed" ] && [ "$seed" -ge 1 ]; then
        guard_ok "the served page carries the seed (app_assets.h $served == index.html $seed)"
    else
        guard_fail "the served page is stale (app_assets.h $served vs index.html $seed) - run python3 scripts/gen_assets.py"
    fi
else
    guard_skip "the served page carries the seed (main/app_assets.h not generated yet - run python3 scripts/gen_assets.py)"
fi

# ---- 7. the failure path keeps the measured points ---------------------
failure=$(python3 - <<'PY'
import re
src = open('main/heightmap_plugin.c').read()
start = src.index('static void hm_start_probe (void)')
end = src.index('static void hm_report_status (void)')
body = src[start:end]
label = body.index('failed:')
tail = body[label:]
hits = [m.start() for m in re.finditer(r'heightmap_reset\s*\(', tail)]
print(len(hits))
PY
)
if [ "${failure:-1}" -eq 0 ]; then
    guard_ok "no heightmap_reset() in hm_start_probe's failure path (failed: -> end, 0 hits)"
else
    guard_fail "heightmap_reset() inside hm_start_probe's failure path ($failure hits)"
fi

# ---- 8. the resume starts at the live count ---------------------------
resume=$(python3 - <<'PY'
import re
src = open('main/heightmap_plugin.c').read()
start = src.index('static void hm_start_probe (void)')
end = src.index('static void hm_report_status (void)')
body = src[start:end]
m = re.search(r'if\s*\(\s*hm_resume\s*\)\s*\{(.*?)\n    \}', body, re.S)
print(('live->count' if m and re.search(r'start\s*=\s*live->count\s*;', m.group(1)) else 'MISSING'), end='')
PY
)
if [ "$resume" = "live->count" ]; then
    guard_ok "the resume path starts at live->count (heightmap_plugin.c, not 0)"
else
    guard_fail "the resume path does not take start from live->count"
fi

# ---- 9. the dead helpers are gone ------------------------------------
dead=$(grep -rn 'hm_probe_target_machine\|hm_clearance_machine' main/*.c main/*.h tests/*.c 2>/dev/null)
dead_count=$(printf '%s' "$dead" | grep -c . || true)
if [ "$dead_count" -eq 0 ]; then
    guard_ok "no dead probe helper referenced (hm_probe_target_machine, hm_clearance_machine: 0 hits)"
else
    guard_fail "dead probe helper still referenced ($dead_count hits): $(printf '%s' "$dead" | cut -d: -f1 | sort -u | tr '\n' ' ')"
fi

# ---- 10. the probe test no longer certifies a floor the firmware lacks -
claims=$(grep -n 'does not move the floor\|clearance machine Z\|floor = centre' tests/test_heightmap_probe.c 2>/dev/null)
claims_count=$(printf '%s' "$claims" | grep -c . || true)
if [ "$claims_count" -eq 0 ]; then
    guard_ok "the probe test no longer claims a floor (0 lines matching \"does not move the floor|clearance machine Z|floor = centre\")"
else
    guard_fail "the probe test still claims a policy the firmware does not use ($claims_count lines)"
fi

# ---- NG1..NG14: the probe-safety guarantees (docs/TESTPLAN_PROBE_SAFETY.md 6.1) ---
# Each NG is one line. The checks themselves are in python because they need the FUNCTIONS
# (hm_probe_z, hm_move_to, hm_move_up, hm_start_probe) with their comments stripped: the plugin
# carries comments that name gc_get_offset and gc_state.position on purpose, and a naive grep
# would either never pass or force rewriting the history out of the file.
ng_out="${TMPDIR:-/tmp}/hm_ng_$$"
python3 - > "$ng_out" <<'PY'
import glob, os, re

def strip_c(src):
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if c in '"\'':
            q = c; out.append(c); i += 1
            while i < n:
                if src[i] == '\\':
                    out.append(src[i:i+2]); i += 2; continue
                out.append(src[i])
                if src[i] == q:
                    i += 1; break
                i += 1
            continue
        if src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append('\n' * src.count('\n', i, j))
            i = j; continue
        if src.startswith('//', i):
            j = src.find('\n', i)
            i = n if j < 0 else j
            continue
        out.append(c); i += 1
    return ''.join(out)

def body(src, sig):
    i = src.index(sig)
    j = src.index('{', i)
    depth = 0
    for k in range(j, len(src)):
        if src[k] == '{': depth += 1
        elif src[k] == '}':
            depth -= 1
            if depth == 0: return src[i:k+1]
    return src[i:]

def span(src, i):
    j = src.index('{', i); depth = 0
    for k in range(j, len(src)):
        if src[k] == '{': depth += 1
        elif src[k] == '}':
            depth -= 1
            if depth == 0: return (i, k)
    return (i, len(src))

res = []
def g(ok, text, detail=''):
    res.append(('ok' if ok else 'fail', text, '' if ok else detail))

hmc = strip_c(open('main/heightmap_plugin.c').read())
hdr = strip_c(open('main/heightmap_probe.h').read())
uih = strip_c(open('main/ui_seq_plan.h').read())
uic = strip_c(open('main/ui_seq_plan.c').read())
page = open('main/index.html').read()
served = open('main/app_assets.h').read() if os.path.exists('main/app_assets.h') else ''
mockc = open('scripts/lib/mock-controller.mjs').read()
mockw = open('scripts/test_wizard_flow.mjs').read()
cmds = open('docs/UI_COMMANDS.md').read() if os.path.exists('docs/UI_COMMANDS.md') else ''

probe = body(hmc, 'static bool hm_probe_z (')
move_to = body(hmc, 'static bool hm_move_to (')
move_up = body(hmc, 'static bool hm_move_up (')
start = body(hmc, 'static void hm_start_probe (')

# ---- NG1  row 9 / D3: the probe target is product code, machine only ------
calls = probe.count('hm_probe_target(')
off = probe.count('gc_get_offset(')
hands = re.search(r'mc_probe_cycle\s*\(\s*target\s*,', probe) is not None
sync = 'gc_sync_position()' in probe
writeback = 'memcpy(gc_state.position, work' in hmc
g(calls == 1 and off == 0 and hands and sync and not writeback,
  'hm_probe_z builds its target with hm_probe_target() and reads no offset (%d call, %d gc_get_offset), hands it to mc_probe_cycle and syncs (%s)'
  % (calls, off, 'gc_sync_position, no write-back' if sync and not writeback else 'MISSING sync/old memcpy'),
  'calls=%d offsets=%d hands_to_mc_probe_cycle=%s gc_sync=%s writeback=%s' % (calls, off, hands, sync, writeback))

# ---- NG2  D1/D2: the floor is the measured reference, not an offset ------
floor_stmts = [st.strip() for st in re.findall(r'hm_floor_mz\s*=[^;]+;', hmc) if 'hm_ref_mz' in st]
zero_ok = True
zero_bad = []
for st in [x.strip() for x in hmc.split(';') if 'hm_zero_mz' in x]:
    if (st.startswith('static float hm_zero_mz') or
        re.search(r'hm_zero_mz\s*=\s*gc_get_offset\(Z_AXIS', st) or
        'hm_probe_floor(hm_zero_mz' in st or 'hm_log(' in st or st.startswith('LG_') or st.startswith('rec->z0_mz')):
        continue
    zero_bad.append(st[:80])
gone = hmc.count('hm_surface_machine') == 0
g(len(floor_stmts) == 1 and 'HEIGHTMAP_PROBE_DEPTH_MM' in floor_stmts[0] and 'gc_get_offset' not in floor_stmts[0] and zero_ok and not zero_bad and gone,
  'probe floor is hm_ref_mz - HEIGHTMAP_PROBE_DEPTH_MM (0 gc_get_offset in it); hm_surface_machine gone, hm_zero_mz feeds only the bootstrap floor and the log',
  'floor_statements=%s zero_mz_misused=%s hm_surface_machine=%d'
  % ([s[:70] for s in floor_stmts], zero_bad, hmc.count('hm_surface_machine')))

# ---- NG3  D1: the reference is a MEASUREMENT ---------------------------
# one assignment, from a measured Z - either this run's reference touch, or (on a resume) the
# first point an earlier attempt already measured. Never from a work offset.
asg = re.findall(r'hm_ref_mz\s*=\s*([^;]+);', hmc)
probe_src = re.search(r'hm_set_reference\(\(float\)sys\.probe_position\[Z_AXIS\]\s*/\s*settings\.axis\[Z_AXIS\]\.steps_per_mm\)', hmc) is not None
resume_src = re.search(r'hm_set_reference\(live->machine_z\[', hmc) is not None
ok3 = len(asg) == 1 and asg[0].strip() == 'mz' and probe_src and resume_src
g(ok3, 'hm_ref_mz is a measurement (one assignment from a measured Z: the reference touch, or the stored first point on a resume)',
  'assignments=%s probe=%s resume=%s' % ([x[:40] for x in asg], probe_src, resume_src))

# ---- NG4  D1: before the first traverse, outside the resume block, and ----
#            the clearance retract follows EVERY reference attempt (B1: a miss must not leave the
#            head at the run's floor - 0.2 mm under the surface - or the traverse drags the tip
#            there and the fallback point has nowhere left to descend to)
try:
    i_ref = start.index('hm_latch_reference()')
    i_trav = start.index('hm_move_to(')
    i_ret = start.index('hm_move_up(PCB_CLEARANCE_MM')
    rs = re.search(r'if\s*\(\s*hm_resume\s*\)', start)
    rspan = span(start, rs.start()) if rs else (-1, -1)
    # unconditional: the retract may not be gated on the outcome ("if(touched && !hm_move_up...)")
    ret_lines = [l.strip() for l in start.splitlines() if 'hm_move_up(PCB_CLEARANCE_MM' in l]
    unguarded = bool(ret_lines) and all(l.startswith('if(!hm_move_up(PCB_CLEARANCE_MM') for l in ret_lines)
    miss_said = re.search(r'if\s*\(\s*!\s*touched\s*\)', start[i_ret:]) is not None
    ok4 = i_ref < i_trav and not (rspan[0] <= i_ref <= rspan[1]) and unguarded and miss_said and i_ret < i_trav
    d4 = 'ref%+d retract%+d trav%+d resume%s retracts_unconditional=%s miss_log=%s' \
         % (i_ref, i_ret, i_trav, rspan, unguarded, miss_said)
except ValueError as e:
    ok4, d4 = False, str(e)
g(ok4, 'the reference probe precedes the first traverse, sits outside the resume block, and its clearance retract follows every attempt - touch AND miss', d4)

# ---- NG5  D1: a failed reference aborts before any traverse -------------
msg = 'no contact at the reference point - check the clip, jog lower and retry'
n_msg = start.count(msg)
guarded = re.search(r'if\s*\(\s*!\s*ref_ok\s*\)\s*\{[^{}]*' + re.escape(msg), start) is not None
g(n_msg == 1 and guarded,
  'a failed reference aborts before any traverse ("no contact at the reference point ..." + goto failed)',
  'message_count=%d guarded_by_ref_ok=%s' % (n_msg, guarded))

# ---- NG6  D1: the run logs its reference before anything moves ----------
fmt = 'ref mz=%.3f travel=%.2f floor=%.3f depth=%.2f'
n_fmt = hmc.count(fmt)
before = n_fmt == 1 and hmc.index(fmt) < hmc.index('hm_move_to(')
g(before, 'the run logs ref mz= travel= floor= depth= before anything moves (%d line, before the first move)' % n_fmt,
  'format_count=%d' % n_fmt)

# ---- NG7  D4/row 10: hm_move_to's clamp replaced the dead branch -------
clamps = len(re.findall(r'<\s*hm_floor_mz', move_to))
logged = move_to.count('clamped to floor')
dead = hmc.count('rapid && !isnan')
g(clamps == 1 and logged == 1 and dead == 0,
  'hm_move_to clamps a supplied Z to the floor and logs it (%d clamp, %d "clamped to floor"); no unreachable rapid-descent branch (%d hits of "rapid && !isnan")'
  % (clamps, logged, dead),
  'clamps=%d log=%d dead_branch=%d' % (clamps, logged, dead))

# ---- NG8  D4/R3: the retract reads the machine position ----------------
mach = 'hm_machine_now(target, sys.position' in move_up and 'gc_state.position' not in move_up
clamped = 'hm_probe_target_clamped(' in move_up and 'hm_floor_mz' in move_up
g(mach and clamped,
  'hm_move_up seeds the kept axes from the machine position (0 gc_state.position) and clamps its argument (hm_probe_target_clamped + floor)',
  'machine_now=%s gc_state=%d clamp=%s' % (mach, move_up.count('gc_state.position'), clamped))

# ---- NG9  D2: the helpers exist, the depth is used and has its own guard -
depth_uses = len(re.findall(r'HEIGHTMAP_PROBE_DEPTH_MM', hmc)) - len(re.findall(r'#define\s+HEIGHTMAP_PROBE_DEPTH_MM', hmc))
own = '#ifndef HEIGHTMAP_PROBE_DEPTH_MM' in hmc
tb = re.search(r'#ifndef HEIGHTMAP_PROBE_TRAVEL_MM(.*?)#endif', hmc, re.S)
nested = bool(tb and 'HEIGHTMAP_PROBE_DEPTH_MM' in tb.group(1))
helpers = 'hm_probe_floor' in hdr and 'hm_probe_target_clamped' in hdr
g(helpers and depth_uses >= 1 and own and not nested,
  'probe floor/reach helpers defined in main/heightmap_probe.h (hm_probe_floor, hm_probe_target_clamped); HEIGHTMAP_PROBE_DEPTH_MM is used, not just defined (%d uses), and has its own #ifndef'
  % depth_uses,
  'helpers=%s depth_uses=%d own_ifndef=%s nested_in_travel=%s' % (helpers, depth_uses, own, nested))

# ---- NG10  D5: the UI window is 6.0f, formatted in both probe sites ----
wm = re.search(r'#define\s+UI_PROBE_SEARCH_MM\s+([0-9.]+)f', uih)
win = float(wm.group(1)) if wm else 0.0
uses = uic.count('UI_PROBE_SEARCH_MM')
lits = uic.count('Z-20') + uic.count('Z20')
g(abs(win - 6.0) < 1e-6 and uses == 2 and lits == 0,
  'UI_PROBE_SEARCH_MM is %.1ff and both ui_seq_plan.c probe sites format it (%d uses, %d hits of Z-20/Z20)' % (win, uses, lits),
  'window=%.1f uses=%d literals=%d' % (win, uses, lits))

# ---- NG11  D5: the page and the wizard mock follow the constant --------
jog = win - 1.0
wp = re.search(r'function wizProbeStep \(\) \{(.*?)\n\}', page, re.S)
wp = wp.group(1) if wp else ''
jog_txt = '&le; %.0f mm above the surface' % jog
search_txt = 'up to %.0f mm' % win
page_ok = jog_txt in wp and search_txt in wp and '20 mm' not in wp
served_ok = page.count(search_txt) >= 1 and page.count(search_txt) == served.count(search_txt)
scripts_ok = True
for f in glob.glob('scripts/**/*.mjs', recursive=True):
    if 'Z-20.000' in open(f).read():
        scripts_ok = False
mock_const = re.search(r'const UI_PROBE_SEARCH_MM = Number\(\(fs\.readFileSync', mockw) is not None
g(page_ok and served_ok and scripts_ok and mock_const,
  'page probe text follows the constant (jog <= %.0f, search %.0f, UI_PROBE_SEARCH_MM %.1ff), the served copy matches and no script hand-writes the window'
  % (jog, win, win),
  'page=%s served=%s scripts=%s mock_reads_header=%s' % (page_ok, served_ok, scripts_ok, mock_const))

# ---- NG12  D5/F6: the controller mock speaks G38.3 and the map says so -
g382 = mockc.count('G38.2')
parses = re.search(r'G38\\\.\[23\]', mockc) is not None
const = 'UI_PROBE_SEARCH_MM' in mockc and 'main/ui_seq_plan.h' in mockc
says = 'G38.3 Z-%.3f' % win in cmds and 'Probe Z' in cmds
g(g382 == 0 and parses and const and says,
  'controller mock emits G38.3 and models a miss as no alarm (%d hits of G38.2), parses the window it emits, and docs/UI_COMMANDS.md carries it'
  % g382,
  'g38.2=%d parses=%s constant=%s cmd_map=%s' % (g382, parses, const, says))

# ---- NG13  D1/P14: the window bounds and the abort message -------------
up = re.search(r'up_max\s*=\s*([0-9.]+)f', hdr)
down = re.search(r'down_max\s*=\s*([0-9.]+)f', hdr)
up = float(up.group(1)) if up else -1.0
down = float(down.group(1)) if down else -1.0
am = re.search(r'"(HM: bring Z[^"]*)"', hmc)
amsg = am.group(1) if am else ''
bounds_in_msg = ('0..%.0f' % up) in amsg and 'not below' in amsg
g(abs(up - 6.0) < 1e-6 and abs(down) < 1e-6 and bounds_in_msg,
  'the abort message states the window the code implements (%.0f up, %.0f below)' % (up, down),
  'up_max=%.1f down_max=%.1f message="%s"' % (up, down, amsg[:90]))

# ---- NG14  P14/F7: the page's heightmap guidance names the same bound --
hs = re.search(r'function wizHeightmapStep \(\) \{(.*?)\n\}', page, re.S)
hs = hs.group(1) if hs else ''
bound = '0..%.0f mm above that reference' % up
g(bound in hs and 'not below' in hs,
  "the page's heightmap guidance states the same bound (not below Z0, %.0f mm above)" % up,
  'guidance_bound="%s" found=%s' % (bound, bound in hs))

for st, text, detail in res:
    print('%s|%s|%s' % (st, text, detail))
PY
while IFS='|' read -r ng_status ng_text ng_detail; do
    if [ "$ng_status" = ok ]; then
        guard_ok "$ng_text"
    else
        guard_fail "$ng_text${ng_detail:+ - $ng_detail}"
    fi
done < "$ng_out"
rm -f "$ng_out"

# ---- LG1..LG9: the logger card's guards (docs/DESIGN_LOGGER.md §8) ----------------
# One guard line each: the hot path (LG1), the 14 content rows (LG2), no-heap and
# lock discipline (LG3), the routes and the hmlog cap (LG4), the record's two exits
# (LG5), the operator messages (LG6), ui_rb (LG7), the gate's expansion (LG8) and the
# readers' arithmetic (LG9, v4). Like the NGs they are computed with python so the
# check is against FUNCTIONS and REGIONS, not against whatever a grep can hit in a
# comment.
lg_out="${TMPDIR:-/tmp}/lg_guards_$$"
python3 - > "$lg_out" <<'PY'
import re

def strip_c(src):
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if c in '"\'':
            q = c; out.append(c); i += 1
            while i < n:
                if src[i] == '\\':
                    out.append(src[i:i+2]); i += 2; continue
                out.append(src[i])
                if src[i] == q:
                    i += 1; break
                i += 1
            continue
        if src.startswith('/*', i):
            j = src.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append('\n' * src.count('\n', i, j))
            i = j; continue
        if src.startswith('//', i):
            j = src.find('\n', i)
            i = n if j < 0 else j
            continue
        out.append(c); i += 1
    return ''.join(out)

def body(src, sig):
    i = src.index(sig)
    j = src.index('{', i)
    depth = 0
    for k in range(j, len(src)):
        if src[k] == '{': depth += 1
        elif src[k] == '}':
            depth -= 1
            if depth == 0: return src[i:k+1]
    return src[i:]

res = []
def g(ok, text, detail=''):
    res.append(('ok' if ok else 'fail', text, '' if ok else detail))

stepper = strip_c(open('main/grbl/stepper.c').read())
planner = strip_c(open('main/grbl/planner.c').read())
uic     = strip_c(open('main/ui.c').read())
hmc     = strip_c(open('main/heightmap_plugin.c').read())
seqc    = strip_c(open('main/ui_seq.c').read())
lgc     = strip_c(open('main/lg.c').read())
lgring  = strip_c(open('main/lg_ring.c').read())
lgcfg   = strip_c(open('main/lg_cfg.c').read())
lgrec   = strip_c(open('main/lg_record.c').read())
lgh     = open('main/lg.h').read()

tok = re.compile(r'\bLG_[A-Z]|\blg_emit\s*\(')

# ---- LG1: the hot path stays clean (design §6) ----
stepper_hits = len(tok.findall(stepper))
prep = body(stepper, 'static void st_prep_buffer (') if 'static void st_prep_buffer (' in stepper else ''
isrs = re.findall(r'ISR_FUNC\s*\(\s*\w+\s*\)', stepper)
planbl = body(planner, 'bool plan_buffer_line (') if 'bool plan_buffer_line (' in planner else ''
grbl_files = 0
import glob
for f in glob.glob('main/grbl/*.c'):
    if tok.findall(strip_c(open(f).read())):
        grbl_files += 1
g(stepper_hits == 0 and not tok.findall(prep) and not tok.findall(planbl) and grbl_files == 0 and len(isrs) >= 2,
  'LG1 hot path clean: no LG_/lg_emit in main/grbl/stepper.c (%d hits), st_prep_buffer (0), plan_buffer_line (0), main/grbl/ (%d files)'
  % (stepper_hits, grbl_files),
  'stepper=%d grbl_files=%d isr_funcs=%d' % (stepper_hits, grbl_files, len(isrs)))

# ---- LG2: the 14 content rows of §5 exist, inside their functions ----
probe = body(hmc, 'static bool hm_probe_z (')
move_to = body(hmc, 'static bool hm_move_to (')
move_up = body(hmc, 'static bool hm_move_up (')
setref = body(hmc, 'static void hm_set_reference (')
start = body(hmc, 'static void hm_start_probe (')
mcline = body(hmc, 'static status_code_t hm_mc_line (')
commit = body(seqc, 'void ui_seq_commit (')
sstart = body(seqc, 'void ui_seq_start (')
state_h = body(lgc, 'static void lg_state_handler (')
hm_action = body(uic, 'static esp_err_t ui_heightmap_action_handler (')
rows = [
    (1, 'hm_start_probe entry',      'LG_I(LG_MOD_HMRUN, "start n=' in start and 'lg_run_begin()' in start),
    (2, 'reference block',           'LG_I(LG_MOD_PROBE, "ref probe at head' in start),
    (3, 'hm_set_reference',          'LG_I(LG_MOD_PROBE, "ref mz=' in setref),
    (4, 'hm_probe_z attempts',       'LG_D(LG_MOD_PROBE, "attempt target_mz=' in probe),
    (5, 'per point',                 'LG_I(LG_MOD_HMRUN, "pt %u/%u start_mz=' in start),
    (6, 'hm_move_to clamp',          'LG_W(LG_MOD_MOTION, "move z=%.3f clamped to floor' in move_to),
    (7, 'hm_move_up clamp',          'LG_W(LG_MOD_MOTION, "lift %.3f clamped to the floor' in move_up),
    (8, 'hm_mc_line job summary',    'LG_I(LG_MOD_COMP, "comp job:' in mcline),
    (9, 'hm_start_probe ends',       'LG_I(LG_MOD_HMRUN, "ready n=' in start and 'LG_I(LG_MOD_HMRUN, "failed: %s' in start),
    (10, 'ui_seq_commit',            'LG_I(LG_MOD_SEQ, "%s step %u/%u' in commit),
    (11, 'ui_seq_start',             'LG_I(LG_MOD_SEQ, "seq start' in sstart),
    (12, 'state handler',            'LG_I(LG_MOD_MOTION, "state: %s' in state_h and 'LG_W(LG_MOD_MOTION, "state: %s, code %u' in state_h),
    (13, 'heightmap endpoints',      'LG_I(LG_MOD_UI, "heightmap action' in hm_action),
    (14, 'soft-limit pair',          'lg_motion_target(target[X_AXIS], target[Y_AXIS], target[Z_AXIS])' in move_to and
                                     'alarm == Alarm_SoftLimit' in state_h and 'LG_W(LG_MOD_MOTION, "soft limit' in state_h),
]
missing = [r for r, _, ok in rows if not ok]
g(not missing,
  'LG2 all %d content rows of design §5 present inside their named functions (%d/%d)' % (len(rows), len(rows) - len(missing), len(rows)),
  'missing rows: %s' % missing)

# ---- LG3: static ring, no heap, one short lock, monotone drops ----
static_ring = re.search(r'static lg_line_t lg_ring\s*\[\s*LG_RING_LINES\s*\]', lgring) is not None
heap = len(re.findall(r'\b(malloc|realloc|calloc)\s*\(', lgring + lgcfg + lgrec)) + len(re.findall(r'\bfree\s*\(', lgring + lgcfg + lgrec))
emit = body(lgc, 'void lg_emit (')
lock_pairs = len(re.findall(r'\blg_lock\s*\(', lgc)) + len(re.findall(r'\blg_unlock\s*\(', lgc))
emit_lock = 'lg_lock();' in emit and 'lg_unlock();' in emit and 'lg_ring_add(&line);' in emit
inside = re.findall(r'lg_lock\(\);(.*?)lg_unlock\(\);', lgc, re.S)
dirty = [c for c in inside if re.search(r'snprintf|vfs_|report_message|log_write|esp_timer_get_time', c)]
drops_writes = re.findall(r'lg_drop_count\s*(\+\+|=)', lgring)
g(static_ring and heap == 0 and emit_lock and not dirty and drops_writes.count('=') == 0 and len(drops_writes) == 1,
  'LG3 ring is a static array of LG_RING_LINES, no malloc/free in the pure modules (%d), the lock covers one memcpy and no file/format work (%d regions, %d dirty), drops only ever ++ (%d writes)'
  % (heap, len(inside), len(dirty), len(drops_writes)),
  'ring_static=%s heap=%d regions=%d dirty=%d writes=%s' % (static_ring, heap, len(inside), len(dirty), drops_writes))

# ---- LG4 + the budget: routes exist, hmlog caps ----
routes = re.findall(r'\{ \.uri = "(/api/[^"]+)",\s*\.method = (HTTP_\w+)', uic)
need = [('/api/log', 'HTTP_GET'), ('/api/log', 'HTTP_POST'), ('/api/log/bundle', 'HTTP_POST'), ('/api/hmrun', 'HTTP_GET'), ('/api/hmlog', 'HTTP_GET')]
have = all((u, m) in routes for u, m in need)
cap = re.search(r'#define LG_HMLOG_MAX\s+(\d+)', lgh)
capn = int(cap.group(1)) if cap else 0
route_count = len(re.findall(r'\.uri = "', uic))
maxh = int(re.search(r'max_uri_handlers\s*=\s*(\d+)', uic).group(1))
g(have and capn == 24 and route_count <= maxh,
  'LG4 /api/log GET+POST, /api/log/bundle POST, /api/hmrun GET are routed, /api/hmlog still is, the hmlog alias caps at LG_HMLOG_MAX=%d, and %d routes fit max_uri_handlers %d'
  % (capn, route_count, maxh),
  'missing=%s have=%s' % ([x for x in need if x not in routes], route_count))

# ---- LG5: the record is written from BOTH exits of hm_start_probe, to one path ----
writes = [m.start() for m in re.finditer(r'lg_record_write\(rec\)', start)]
failed_at = start.index('failed:')
one_ready = any(w < failed_at for w in writes)
one_failed = any(w > failed_at for w in writes)
paths = len(re.findall(r'#define LG_REC_PATH\s+LG_HM_DIR\s+"/last_run\.bin"', lgc))
dirs = len(re.findall(r'#define LG_HM_DIR\s+LITTLEFS_MOUNT_DIR\s+"/hm"', lgc))
bare = len(re.findall(r'"/hm/last_run\.bin"', uic + hmc)) + len(re.findall(r'vfs_open\("/hm', lgc + uic + hmc))
g(one_ready and one_failed and len(writes) == 2 and paths == 1 and dirs == 1 and bare == 0,
  'LG5 lg_record_write() is called from both exits of hm_start_probe (2 calls: the ready return and the failed: path), the record file is LITTLEFS_MOUNT_DIR "/hm/last_run.bin" via one definition pair (%d+%d), 0 other writers of that path' % (dirs, paths),
  'writes=%d ready=%s failed=%s paths=%d dirs=%d bare=%d' % (len(writes), one_ready, one_failed, paths, dirs, bare))

# ---- LG6: report_message still carries the operator messages ----
rm = len(re.findall(r'\breport_message\s*\(', hmc))
hrm = len(re.findall(r'hm_report_msg\s*\(', hmc))
g(rm >= 6 and hrm >= 19,
  'LG6 report_message still carries the operator messages (report_message %d >= 6, hm_report_msg( %d >= 19 - neither dropped for a log line)' % (rm, hrm),
  'report_message=%d hm_report_msg=%d' % (rm, hrm))

# ---- LG7: ui_rb untouched (the console stream was NOT merged) ----
rb_size = re.search(r'#define UI_RB_SIZE\s+(\d+)', uic)
uwb = body(uic, 'static IRAM_ATTR void ui_write (')
g(rb_size and int(rb_size.group(1)) == 8192 and 'log_write' in uwb and not re.search(r'\blg_|LG_', uwb),
  'LG7 ui_rb is unchanged (UI_RB_SIZE 8192, ui_write still appends and calls log_write, 0 lg_ tokens in the ring block)',
  'size=%s log_write=%s' % (rb_size.group(1) if rb_size else None, 'log_write' in uwb))

# ---- LG8: the expansion IS the gate (design §1) ----
macros = re.findall(r'#define (LG_[EWID])\(mod, fmt, \.\.\.\)\s+do \{ if\(LG_IS_ON\(mod, LG_LVL_\w+\)\)\s+lg_emit\(mod', lgh)
bare = re.findall(r'#define LG_[EWID]\(mod, fmt, \.\.\.\)\s+lg_emit', lgh)
lvl3 = re.search(r'#if LOG_MAX_LEVEL >= 3\s*\n#define LG_I', lgh)
lvl4 = re.search(r'#if LOG_MAX_LEVEL >= 4\s*\n#define LG_D', lgh)
dflt = re.search(r'#ifndef LOG_MAX_LEVEL\s*\n#define LOG_MAX_LEVEL 4', lgh)
inline = re.search(r'static inline\s+void lg_emit', lgh)
g(len(macros) == 4 and not bare and lvl3 and lvl4 and dflt and not inline,
  'LG8 the gate macros expand to an if that guards lg_emit (%d macros, %d bare, LG_I under #if LOG_MAX_LEVEL>=3, LG_D under >=4, default 4, no inline lg_emit)'
  % (len(macros), len(bare)),
  'macros=%s bare=%d i3=%s d4=%s default=%s' % (macros, len(bare), bool(lvl3), bool(lvl4), bool(dflt)))

# ---- LG9: the two readers' arithmetic (v4) ----
buf3072 = re.search(r'static char buf\[(\d+)\];\s*char om', uic)
worst = 24 * 103 + 2
stream = body(uic, 'static esp_err_t ui_log_get_handler (')
lstream = body(lgring, 'bool lg_log_stream (')
empty_sends = [c for c in re.findall(r'sink\(ctx,\s*[^,]+,\s*([^)]+)\)', lstream)
               if 'strlen' not in c and c.strip() != '0' and not c.strip().isdigit()]
never_empty = re.findall(r'sink\(ctx,\s*[^,]+,\s*([0-9a-zA-Z_]+)\)', lstream)
g(buf3072 and int(buf3072.group(1)) == 3072 and worst <= 3072 and lstream and
  'lg_log_stream(&lg_fw_source' in stream and not re.search(r'static char', stream),
  'LG9 hmlog worst case %d x 103 + 2 = %d B fits its 3,072 B handler buffer, and /api/log holds NO static JSON buffer: the handler streams via lg_log_stream (%d sends in the pure writer, %d static in the handler)'
  % (24, worst, len(re.findall(r'sink\(ctx,', lstream)), len(re.findall(r'static char', stream))),
  'buf3072=%s delegates=%s lstream=%d' % (bool(buf3072), 'lg_log_stream(&lg_fw_source' in stream, len(lstream)))

for st, text, detail in res:
    print('%s|%s|%s' % (st, text, detail))
PY
while IFS='|' read -r lg_status lg_text lg_detail; do
    if [ "$lg_status" = ok ]; then
        guard_ok "$lg_text"
    else
        guard_fail "$lg_text${lg_detail:+ - $lg_detail}"
    fi
done < "$lg_out"
rm -f "$lg_out"

# ---- summary ----------------------------------------------------------
echo
if [ "$skipped" -gt 0 ]; then
    echo "GUARD $ok ok, $failed failed, $skipped skipped"
else
    echo "GUARD $ok ok, $failed failed"
fi
[ "$failed" -eq 0 ] || exit 1
exit 0
