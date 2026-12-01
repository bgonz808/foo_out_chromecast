#!/bin/bash
# The state audit: what the player costs the machine in each state - never played,
# playing, casting (the picture test, no device), playing again 5 s, 30 s and 60 s after
# the cast - so that "after a cast" can be held against "never cast", and both against
# the player without our component. Sandbox foobar2000 on a hidden desktop (a minimal
# player: few components, a small library - what ours adds shows clearly; a player
# with much configured is read with threads.ps1 and by_component.py instead).
#
#   state_audit.sh <component dll | none> <out.txt> [visualizer guid] [on demand 0|1]
#   none: our component is parked for the run (the player as if it was never installed)
#   FOC_SANDBOX: the portable foobar2000;  FOC_TRACK: a track longer than three minutes
#
# First the start (startup.ps1): how long until the player has settled, and the
# processor time, page faults and modules that took. Then a line a state (state_line.py): context switches and cycles a second (all threads,
# 8 s), processor, page faults, what it holds (procstat.ps1: private and working MB,
# handles, threads, GDI and USER objects, the card's MB), its modules' count, what of
# it is ours, and the components whose threads cost most (by_component.py). The same
# figures go to <out>.tsv, which perf_gate.py compares between runs and builds. Then
# what the process is made of that
# it was not before the cast: modules loaded since, threads more than then, handles
# by kind (handles.ps1).
HERE="$(cd "$(dirname "$0")" && pwd)"
H="${FOC_SANDBOX:?the sandbox foobar2000 folder}"
TRACK="${FOC_TRACK:?a long track}"
DLL="$1"; OUT="$2"; VISUALIZER="${3:-3247C894-E585-4025-A866-C7D4933FB2E3}"; STEPPED="${4:-1}"
export MSYS2_ARG_CONV_EXCL='*'
LIKE="*$(basename "$H")*"
D="$(cygpath -w "$HERE/desk.ps1")"; EXE="$(cygpath -w "$H/foobar2000.exe")"
OURS="$H/profile/user-components-x64/foo_out_chromecast/foo_out_chromecast.dll"
WORK="$(cygpath -m "$(mktemp -d)")"   # (a path Windows programs take: arguments are not converted here)
CAST=40   # seconds of the cast: long enough to sample its middle

ps1() { powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$HERE/$1")" "${@:2}" | tr -d '\r'; }
desk() { powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$D" -Desktop foc-audit -Exe "$EXE" -Arguments "$1" > /dev/null; }
stop_sandbox() { powershell.exe -NoProfile -Command "Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like '$LIKE' } | Stop-Process -Force" > /dev/null 2>&1; }

if [ "$(ps1 procstat.ps1 -Like "$LIKE")" != "gone" ]; then echo "sandbox busy"; exit 1; fi
if [ "$DLL" = "none" ]; then mv "$OURS" "$WORK/parked.dll" || exit 1; else cp "$DLL" "$OURS" || exit 1; fi
python -I - "$H/profile/config.sqlite" "$VISUALIZER" "$STEPPED" "$CAST" <<'PY'
import sqlite3, sys
c = sqlite3.connect(sys.argv[1])
WASAPI = "D41D2423-FBB0-4635-B233-7054F79814AB"; DEFAULT = "00000000-0000-0000-0000-000000000000"
for k, v in {"core.output.mode": WASAPI, "core.output.device": DEFAULT,
             "foo_out_chromecast.video.visualiser": sys.argv[2]}.items():
    c.execute("insert or replace into configStrings(name,value) values(?,?)", (k, v))
c.execute("insert or replace into configReals(name,value) values(?,?)", (f"core.output.{WASAPI}.{DEFAULT}.volume", -100.0))
for k, v in {"foo_out_chromecast.video.send_picture": 0, "foo_out_chromecast.video.start_file": 1,
             "foo_out_chromecast.video.picture_test_seconds": int(sys.argv[4]),
             "foo_out_chromecast.video.picture_test_idle_seconds": 0,
             "foo_out_chromecast.video.picture_test_burst": 1,
             "foo_out_chromecast.video.picture_test_stepped": int(sys.argv[3]),
             "foo_out_chromecast.picture_zero_copy": 1,
             "foo_out_chromecast.video.picture_test_canvas_in_memory": 0,
             "foo_out_chromecast.video.picture_test_gl_readback": 0,
             "foo_out_chromecast.video.picture_test_gl_direct": 0}.items():
    c.execute("insert or replace into configInts(name,value) values(?,?)", (k, v))
c.commit()
PY

# One state's line: the threads' switches and cycles over 8 s, the processor and the
# page faults over the same time, and what the process holds at its end.
sample() {
  local before after t0 t1 modules
  before="$(ps1 procfacts.ps1 -Like "$LIKE" -Counters)"; t0=$(date +%s.%N)
  if [ "$before" = "gone" ]; then echo "$LABEL | $1 | not running" >> "$OUT"; return; fi
  ps1 threads.ps1 -ProcessId "${before%% *}" -Seconds 8 -Top 2000 > "$WORK/threads.txt"
  after="$(ps1 procfacts.ps1 -Like "$LIKE" -Counters)"; t1=$(date +%s.%N)
  modules="$(ps1 procfacts.ps1 -Like "$LIKE" | grep -c '^module')"
  python -I "$(cygpath -m "$HERE/state_line.py")" "$LABEL" "$RUN" "$1" "$before" "$after" "$t0" "$t1" "$WORK/threads.txt" \
    "$(ps1 procstat.ps1 -Like "$LIKE")" "$modules" "$(cygpath -m "${OUT%.txt}.tsv")" >> "$OUT"
}

LABEL="$( [ "$DLL" = "none" ] && echo "none" || echo "with:$(sha256sum < "$DLL" | cut -c1-12)" )"
RUN="$(date +%Y%m%d-%H%M%S)"
echo "# $(date '+%Y-%m-%d %H:%M:%S') $LABEL visualizer $VISUALIZER on demand $STEPPED" >> "$OUT"
rm -f "$TEMP/foo_out_chromecast-events.txt"
# The start: watched from before the player is launched until it has settled.
ps1 startup.ps1 -Like "$LIKE" > "$WORK/startup.txt" &
WATCHING=$!
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$D" -Desktop foc-audit -Hold 280 > /dev/null 2>&1 &
sleep 2; desk "/hide"; wait "$WATCHING"
read -r s_seconds s_cpu s_faults s_modules < "$WORK/startup.txt"
if [ -n "$s_modules" ]; then
  echo "$LABEL | 0 start | settled after $s_seconds s | processor $s_cpu s | page faults $s_faults | modules $s_modules" >> "$OUT"
  for pair in "startup_s $s_seconds" "startup_cpu_s $s_cpu" "startup_page_faults $s_faults" "startup_modules $s_modules"; do
    printf '%s\t%s\t0 start\t%s\t%s\n' "$LABEL" "$RUN" "${pair% *}" "${pair#* }" >> "${OUT%.txt}.tsv"
  done
else
  echo "$LABEL | 0 start | not settled within a minute" >> "$OUT"
fi
sleep 8
sample "1 never played"
desk "\"$(cygpath -w "$TRACK")\""; sleep 8
sample "2 playing"
ps1 procfacts.ps1 -Like "$LIKE" > "$WORK/before.txt"
ps1 handles.ps1 -Like "$LIKE" > "$WORK/handles-before.txt"
# From here by the clock: so many seconds after the cast's start (a sample takes about
# 15 s), the same with and without the component.
STARTED=$(date +%s)
at() { local wait=$(( STARTED + $1 - $(date +%s) )); [ "$wait" -gt 0 ] && sleep "$wait"; }
if [ "$DLL" != "none" ]; then
  desk "\"/command:Chromecast picture test\""
  at 12; sample "3 casting"
  at $((CAST + 5)); sample "4 playing, 5 s after the cast"
  at $((CAST + 30)); sample "5 playing, 30 s after the cast"
fi
at $((CAST + 60))
if [ "$DLL" != "none" ]; then sample "6 playing, 60 s after the cast"; else sample "6 playing, as long after"; fi
ps1 procfacts.ps1 -Like "$LIKE" > "$WORK/after.txt"
ps1 handles.ps1 -Like "$LIKE" > "$WORK/handles-after.txt"
{
  echo "$LABEL | made of, at the end, what it was not when it first played:"
  comm -13 <(sort -u "$WORK/before.txt") <(sort -u "$WORK/after.txt") | grep '^module' | sed 's/^/    + /'
  echo "    threads then and now: $(grep -c '^thread' "$WORK/before.txt") -> $(grep -c '^thread' "$WORK/after.txt")"
  diff <(grep '^thread' "$WORK/before.txt" | sort | uniq -c) <(grep '^thread' "$WORK/after.txt" | sort | uniq -c) | grep '^[<>]' | sed 's/^/    /'
  echo "    handles by kind, then -> now (those that changed): $(join <(sort "$WORK/handles-before.txt") <(sort "$WORK/handles-after.txt") -a 1 -a 2 -e 0 -o 0,1.2,2.2 | awk '$2 != $3 { printf "%s %s->%s  ", $1, $2, $3 }')"
  grep -E 'Picture (set up|let go):|Visualizer element|Locks,' "$TEMP/foo_out_chromecast-events.txt" 2>/dev/null | sed 's/^/    /'
} >> "$OUT"
desk "/exit"; sleep 4; stop_sandbox
if [ "$DLL" = "none" ]; then mv "$WORK/parked.dll" "$OURS"; fi
rm -f "$TEMP/foo_out_chromecast-picture-test.mp4"; rm -rf "$WORK"
