#!/bin/bash
# The leak matrix: for every visualizer, route and mode, casts in a row (the picture
# test, no device) in a sandbox foobar2000 on a hidden desktop, with what the process
# holds after each one. What is not given back shows as growth from cast to cast.
#
#   leak_matrix.sh <component dll> <results.tsv> <deadline, as date -d takes it> [casts a cell] [cells]
#   cells: only those whose name matches this (grep -E), e.g. '^projectm'
#   FOC_SANDBOX: the portable foobar2000 (with profile/ and our component installed)
#   FOC_TRACK:   a track longer than the whole run of a cell
#
# Every measurement is appended to the results as it is taken, so a run that is stopped
# keeps what it has; a cell that finished ("# done <cell>") is skipped when the same
# results file is given again. No cell is started that could not finish by the deadline,
# and a running one stops at it. Summary: leak_summary.py <results.tsv>. Beside the
# results, <results>-stages.txt: what each part took to set up and let go of, a cast,
# and which kinds of handles a cell's casts left more of.
HERE="$(cd "$(dirname "$0")" && pwd)"
H="${FOC_SANDBOX:?the sandbox foobar2000 folder}"
TRACK="${FOC_TRACK:?a long track}"
DLL="$1"; OUT="$2"; DEADLINE=$(date -d "$3" +%s) || exit 1; N="${4:-14}"; ONLY="${5:-.}"
export MSYS2_ARG_CONV_EXCL='*'
D="$(cygpath -w "$HERE/desk.ps1")"; STAT="$(cygpath -w "$HERE/procstat.ps1")"; EXE="$(cygpath -w "$H/foobar2000.exe")"
CAST=12    # seconds of each cast
CYCLE=24   # seconds from one cast's start to the next, about (for the deadline)
SETTLE=10  # seconds from the cast's end (its "written" event) to the measurement
EVENTS="$TEMP/foo_out_chromecast-events.txt"

SA=3247C894-E585-4025-A866-C7D4933FB2E3; SPECTROGRAM=709234F8-4114-48B6-82EA-1C7AF29592C7
PEAK=AABC24D4-5AA2-4BE4-B38A-E93719EA56A8; SCOPE=5B6DBE39-18FB-4122-B7D1-12A2FE46B26E
SPECTRUM=A66E6BA8-CA39-441A-8596-331117FC79A7; PROJECTM=489C7F0E-2073-442B-AF4A-00519912AF70
# name | visualizer | on demand | zero copy | GDI canvas in memory | OpenGL by pixel buffers | OpenGL direct
CELLS="
projectm-demand|$PROJECTM|1|1|0|0|0
sa-demand|$SA|1|1|0|0|0
spectrogram-demand|$SPECTROGRAM|1|1|0|0|0
peak-demand|$PEAK|1|1|0|0|0
scope-demand|$SCOPE|1|1|0|0|0
spectrum-demand|$SPECTRUM|1|1|0|0|0
projectm-live|$PROJECTM|0|1|0|0|0
sa-live|$SA|0|1|0|0|0
spectrogram-live|$SPECTROGRAM|0|1|0|0|0
peak-live|$PEAK|0|1|0|0|0
scope-live|$SCOPE|0|1|0|0|0
spectrum-live|$SPECTRUM|0|1|0|0|0
projectm-demand-pixelbuffers|$PROJECTM|1|1|0|1|0
sa-demand-memory|$SA|1|0|0|0|0
spectrogram-demand-canvasmemory|$SPECTROGRAM|1|1|1|0|0
projectm-demand-memory|$PROJECTM|1|0|0|0|0
peak-demand-memory|$PEAK|1|0|0|0|0
"

sandbox_pids() { powershell.exe -NoProfile -Command "Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like '*$(basename "$H")*' } | ForEach-Object { \$_.Id }" | tr -d '\r'; }
stop_sandbox() { powershell.exe -NoProfile -Command "Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like '*$(basename "$H")*' } | Stop-Process -Force" > /dev/null 2>&1; }
desk() { powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$D" -Desktop foc-leak -Exe "$EXE" -Arguments "$1" > /dev/null; }
stat() { powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$STAT" -Like "*$(basename "$H")*" | tr -d '\r'; }
kinds() { powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$HERE/handles.ps1")" -Like "*$(basename "$H")*" | tr -d '\r'; }
# Waits until the n-th cast of the cell has ended (the test says so on the board, and the
# board writes to the events file), 45 s at the most. Fails if it did not.
cast_ended() {
  for _ in $(seq 1 90); do
    if [ "$(grep -c -E 'Picture test: ([0-9]+ KB written|nothing was playing)' "$EVENTS" 2>/dev/null)" -ge "$1" ]; then return 0; fi
    sleep 0.5
  done
  return 1
}
keys() { python -I - "$H/profile/config.sqlite" "$@" <<'PY'
import sqlite3, sys
c = sqlite3.connect(sys.argv[1])
seconds, visualizer, stepped, zero_copy, canvas, pixel_buffers, direct = sys.argv[2:9]
WASAPI = "D41D2423-FBB0-4635-B233-7054F79814AB"; DEFAULT = "00000000-0000-0000-0000-000000000000"
for k, v in {"core.output.mode": WASAPI, "core.output.device": DEFAULT,
             "foo_out_chromecast.video.visualiser": visualizer}.items():
    c.execute("insert or replace into configStrings(name,value) values(?,?)", (k, v))
c.execute("insert or replace into configReals(name,value) values(?,?)", (f"core.output.{WASAPI}.{DEFAULT}.volume", -100.0))
for k, v in {"foo_out_chromecast.video.send_picture": 0, "foo_out_chromecast.video.start_file": 1,
             "foo_out_chromecast.video.picture_test_seconds": seconds,
             "foo_out_chromecast.video.picture_test_idle_seconds": 0,
             "foo_out_chromecast.video.picture_test_burst": 1,
             "foo_out_chromecast.video.picture_test_stepped": stepped,
             "foo_out_chromecast.picture_zero_copy": zero_copy,
             "foo_out_chromecast.video.picture_test_canvas_in_memory": canvas,
             "foo_out_chromecast.video.picture_test_gl_readback": pixel_buffers,
             "foo_out_chromecast.video.picture_test_gl_direct": direct}.items():
    c.execute("insert or replace into configInts(name,value) values(?,?)", (k, int(v)))
c.commit()
PY
}

if [ -n "$(sandbox_pids)" ]; then echo "sandbox busy"; exit 1; fi
cp "$DLL" "$H/profile/user-components-x64/foo_out_chromecast/foo_out_chromecast.dll" || exit 1
[ -f "$OUT" ] || printf '# cell\trun\tcast\tprivate_mb\tworking_mb\thandles\tthreads\tgdi\tuser\tcard_mb\tcard_shared_mb\n' > "$OUT"
echo "# started $(date '+%Y-%m-%d %H:%M:%S') dll $(sha256sum "$DLL" | cut -c1-16) casts $N deadline $(date -d "@$DEADLINE" '+%H:%M')" >> "$OUT"

for cell in $CELLS; do
  IFS='|' read -r name visualizer stepped zero_copy canvas pixel_buffers direct <<< "$cell"
  if grep -q "^# done $name\$" "$OUT"; then continue; fi
  if ! echo "$name" | grep -q -E "$ONLY"; then continue; fi
  if [ $(( $(date +%s) + N * CYCLE + 40 )) -gt "$DEADLINE" ]; then
    echo "# not started $name: it could not finish by the deadline" >> "$OUT"; continue
  fi
  keys "$CAST" "$visualizer" "$stepped" "$zero_copy" "$canvas" "$pixel_buffers" "$direct"
  rm -rf "$H/profile/crash reports"
  rm -f "$EVENTS"
  run=$(date +%H%M%S)
  powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$D" -Desktop foc-leak -Hold $((N * (CYCLE + 6) + 40)) > /dev/null 2>&1 &
  sleep 1; desk "\"$(cygpath -w "$TRACK")\""; sleep 8
  printf '%s\t%s\t0\t%s\n' "$name" "$run" "$(stat | tr ' ' '\t')" >> "$OUT"
  rm -f "$TEMP/foc-kinds-first.txt"
  ended="done"
  for n in $(seq 1 "$N"); do
    if [ $(( $(date +%s) + CYCLE + 20 )) -gt "$DEADLINE" ]; then ended="stopped at the deadline: $name after $((n - 1)) casts"; break; fi
    desk "\"/command:Chromecast picture test\""
    sleep "$CAST"
    if ! cast_ended "$n"; then echo "# late $name: cast $n had not ended 45 s after its time" >> "$OUT"; fi
    sleep "$SETTLE"
    now="$(stat)"
    if [ "$now" = "gone" ]; then ended="died $name in cast $n"; break; fi
    printf '%s\t%s\t%s\t%s\n' "$name" "$run" "$n" "$(echo "$now" | tr ' ' '\t')" >> "$OUT"
    if [ "$n" = 1 ]; then kinds > "$TEMP/foc-kinds-first.txt"; fi   # (what a first cast loads once is then in)
  done
  # What each part took to set up and to let go of, cast by cast (the board's events);
  # and the handles by kind, after the first cast and after the last (those that changed).
  grep -E 'Picture (set up|let go):|Visualizer element' "$EVENTS" 2>/dev/null | sed "s/^/$name\t/" >> "${OUT%.tsv}-stages.txt"
  kinds > "$TEMP/foc-kinds-after.txt"
  printf '%s\thandles by kind, after cast 1 -> after cast %s: %s\n' "$name" "$N" "$(join <(sort "$TEMP/foc-kinds-first.txt") <(sort "$TEMP/foc-kinds-after.txt") -a 1 -a 2 -e 0 -o 0,1.2,2.2 | awk '$2 != $3 { printf "%s %s->%s  ", $1, $2, $3 }')" >> "${OUT%.tsv}-stages.txt"
  desk "/exit"; sleep 4; stop_sandbox
  if [ -d "$H/profile/crash reports" ]; then
    report=$(ls "$H/profile/crash reports"/*.txt 2>/dev/null | head -1)
    echo "# crash $name: $(sed -n 1,3p "$report" | tr '\r\n' '  ' | cut -c1-200)" >> "$OUT"
  fi
  if [ "$ended" = "done" ]; then echo "# done $name" >> "$OUT"; else echo "# $ended" >> "$OUT"; fi
done
keys 30 "$SA" 1 1 0 0 0
rm -f "$TEMP/foo_out_chromecast-picture-test.mp4"
echo "# finished $(date '+%Y-%m-%d %H:%M:%S')" >> "$OUT"
