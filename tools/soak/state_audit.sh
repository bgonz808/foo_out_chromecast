#!/bin/bash
# The state audit: what the player costs the machine in each state - never played,
# playing, casting (the picture test, no device), playing again 5 s, 30 s and 60 s after
# the cast, stopped - so that "after a cast" can be held against "never cast", and both
# against the player without our component. Sandbox foobar2000 on a hidden desktop.
#
#   state_audit.sh <component dll | none> <out.txt> [visualizer guid] [on demand 0|1]
#   none: our component is parked for the run (the player as if it was never installed)
#   FOC_SANDBOX: the portable foobar2000;  FOC_TRACK: a track longer than three minutes
#
# A line a state: context switches and cycles a second (all threads, 8 s), processor,
# page faults, then what it holds (procstat.ps1: private and working MB, handles,
# threads, GDI and USER objects, the card's MB). Then what the process is made of that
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
  local before after
  before="$(ps1 procfacts.ps1 -Like "$LIKE" -Counters)"; local t0; t0=$(date +%s.%N)
  if [ "$before" = "gone" ]; then echo "$LABEL | $1 | not running" >> "$OUT"; return; fi
  ps1 threads.ps1 -ProcessId "${before%% *}" -Seconds 8 -Top 400 > "$WORK/threads.txt"
  after="$(ps1 procfacts.ps1 -Like "$LIKE" -Counters)"; local t1; t1=$(date +%s.%N)
  python -I - "$LABEL" "$1" "$before" "$after" "$t0" "$t1" "$WORK/threads.txt" "$(ps1 procstat.ps1 -Like "$LIKE")" >> "$OUT" <<'PY'
import re, sys
label, state, s0, s1, t0, t1, path, held = sys.argv[1:9]
a = s0.split(); b = s1.split(); dt = float(t1) - float(t0)
switches = 0.0; cycles = 0.0; top = []
for line in open(path, errors="replace"):
    m = re.match(r"^\s*(\d+)\s+([\d.]+)/s\s+([\d.]+) Mcyc/s.*?pri\s+\d+ (\[[^\]]*\]) start (\S+)", line)
    if m:
        switches += float(m.group(2)); cycles += float(m.group(3))
        if len(top) < 4 and float(m.group(2)) >= 1:
            top.append(f"{float(m.group(2)):.0f}/s {m.group(4) if m.group(4) != '[]' else m.group(5).split('+')[0]}")
h = held.split()
names = ["private MB", "working MB", "handles", "threads", "GDI", "USER", "card MB", "card shared MB"]
holds = " | ".join(f"{n} {v}" for n, v in zip(names, h))
print(f"{label} | {state} | switches {switches:.0f}/s | cycles {cycles:.0f} M/s | cpu {(float(b[2]) - float(a[2])) / dt * 100:.1f}% | "
      f"page faults {(int(b[1]) - int(a[1])) / dt:.0f}/s | {holds} | most switches: {', '.join(top)}")
PY
}

LABEL="$( [ "$DLL" = "none" ] && echo "no component" || sha256sum "$DLL" | cut -c1-12 )"
echo "# $(date '+%Y-%m-%d %H:%M:%S') $LABEL visualizer $VISUALIZER on demand $STEPPED" >> "$OUT"
rm -f "$TEMP/foo_out_chromecast-events.txt"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$D" -Desktop foc-audit -Hold 260 > /dev/null 2>&1 &
sleep 1; desk "/hide"; sleep 10
sample "1 never played"
desk "\"$(cygpath -w "$TRACK")\""; sleep 8
sample "2 playing"
ps1 procfacts.ps1 -Like "$LIKE" > "$WORK/before.txt"
ps1 handles.ps1 -Like "$LIKE" > "$WORK/handles-before.txt"
if [ "$DLL" != "none" ]; then
  desk "\"/command:Chromecast picture test\""; sleep 12
  sample "3 casting"
  sleep $((CAST - 12 - 10 + 5))   # (the sample took about 10 s) - to 5 s after the cast's end
  sample "4 playing, 5 s after the cast"
  sleep 15
  sample "5 playing, 30 s after the cast"
  sleep 20
  sample "6 playing, 60 s after the cast"
else
  sleep 30
  sample "6 playing, as long after"
fi
ps1 procfacts.ps1 -Like "$LIKE" > "$WORK/after.txt"
ps1 handles.ps1 -Like "$LIKE" > "$WORK/handles-after.txt"
desk "/stop"; sleep 5
sample "7 stopped"
{
  echo "$LABEL | made of, at the end, what it was not when it first played:"
  comm -13 <(sort -u "$WORK/before.txt") <(sort -u "$WORK/after.txt") | grep '^module' | sed 's/^/    + /'
  echo "    threads then and now: $(grep -c '^thread' "$WORK/before.txt") -> $(grep -c '^thread' "$WORK/after.txt")"
  diff <(grep '^thread' "$WORK/before.txt" | sort | uniq -c) <(grep '^thread' "$WORK/after.txt" | sort | uniq -c) | grep '^[<>]' | sed 's/^/    /'
  echo "    handles by kind, then -> now (those that changed): $(join <(sort "$WORK/handles-before.txt") <(sort "$WORK/handles-after.txt") -a 1 -a 2 -e 0 -o 0,1.2,2.2 | awk '$2 != $3 { printf "%s %s->%s  ", $1, $2, $3 }')"
  grep -E 'Picture (set up|let go):|Visualizer element' "$TEMP/foo_out_chromecast-events.txt" 2>/dev/null | sed 's/^/    /'
} >> "$OUT"
desk "/exit"; sleep 4; stop_sandbox
if [ "$DLL" = "none" ]; then mv "$WORK/parked.dll" "$OURS"; fi
rm -f "$TEMP/foo_out_chromecast-picture-test.mp4"; rm -rf "$WORK"
