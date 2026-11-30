#!/bin/bash
# The performance gate: what our component costs the player - at its start, merely
# installed, while casting, and after a cast - measured end to end and held against a
# kept baseline. To run before a release and whenever the picture's way changes: it is
# the feedback loop.
#
#   perf_gate.sh [--plan | --dry-run] <component dll> <results folder> [rounds] [baseline.tsv]
#   FOC_SANDBOX, FOC_TRACK: as state_audit.sh
#
# The state audit runs without the component and with it, in turns (rounds times each:
# what the machine does meanwhile lands on both alike), then perf_gate.py gives the
# verdict (exit code 1: a regression against the baseline; 2: it could not run). Without
# a baseline the figures are only printed; perf_gate.py --write-baseline keeps them as
# the next one (docs/measurements/perf-baseline.tsv is the kept one).
#
#   --plan     what would run, how long it takes and when it would be done, and whether
#              everything it needs is there - nothing is run.
#   --dry-run  the verdict's whole way without the player, in seconds: a kept table
#              (fixtures/perf-gate-sample.tsv) against a baseline made of itself (must
#              pass) and against one it is worse than (must fail). Shows what the
#              reports look like, and that a regression is caught (exit code 3: it was not).
#
# Nothing may build or measure beside a real run.
HERE="$(cd "$(dirname "$0")" && pwd)"
RUN_SECONDS=175   # one audit, with or without the component (measured 2026-11-30)
MODE=run
case "$1" in --plan) MODE=plan; shift ;; --dry-run) MODE=dry; shift ;; esac
GATE="$(cygpath -m "$HERE/perf_gate.py")"

if [ "$MODE" = dry ]; then
  WORK="$(cygpath -m "$(mktemp -d)")"
  SAMPLE="$(cygpath -m "$HERE/fixtures/perf-gate-sample.tsv")"
  python -I "$GATE" "$SAMPLE" --write-baseline "$WORK/same.tsv" > /dev/null || exit 3
  echo "== the sample against a baseline of itself (must pass) =="
  python -I "$GATE" "$SAMPLE" --baseline "$WORK/same.tsv" | tail -22; same=${PIPESTATUS[0]}
  # The same table, worse: 60 handles more after a cast, and a thread of ours awake when idle.
  python -I - "$SAMPLE" "$WORK/worse.tsv" <<'PY'
import sys
with open(sys.argv[1], encoding="utf-8") as table, open(sys.argv[2], "w", encoding="utf-8", newline="\n") as out:
    for line in table:
        label, run, state, metric, value = line.rstrip("\n").split("\t")
        if label.startswith("with") and state.startswith("6 ") and metric == "handles":
            value = f"{float(value) + 60:.3f}"
        if label.startswith("with") and state.startswith("1 ") and metric == "ours_switches_s":
            value = f"{float(value) + 20:.3f}"
        out.write("\t".join((label, run, state, metric, value)) + "\n")
PY
  echo; echo "== the sample made worse against that baseline (must fail, naming both) =="
  python -I "$GATE" "$WORK/worse.tsv" --baseline "$WORK/same.tsv" | sed -n '/REGRESSIONS/,$p'; worse=${PIPESTATUS[0]}
  rm -rf "$WORK"
  if [ "$same" = 0 ] && [ "$worse" = 1 ]; then echo; echo "dry run: ok (passes what is the same, catches what is worse)"; exit 0; fi
  echo; echo "dry run: FAILED (the same: exit $same, expected 0; the worse: exit $worse, expected 1)"; exit 3
fi

DLL="$1"; FOLDER="$2"; ROUNDS="${3:-2}"; BASELINE="$4"
if [ "$MODE" = plan ]; then
  seconds=$(( ROUNDS * 2 * RUN_SECONDS + 5 ))
  echo "The performance gate would run:"
  echo "  the state audit $ROUNDS times without the component and $ROUNDS times with it, in turns"
  echo "    each: the start; never played; playing; (with it) casting, 5 s and 30 s after;"
  echo "          60 s after - about $RUN_SECONDS s"
  echo "  then the verdict against: ${BASELINE:-no baseline (figures only)}"
  echo "  about $(( seconds / 60 )) min $(( seconds % 60 )) s; started now, done by $(date -d "+$seconds seconds" +%H:%M)"
  echo "  results in: ${FOLDER:-(no folder given)}"
  echo "It needs:"
  ok=0
  need() { if eval "$2"; then echo "  ok    $1"; else echo "  MISSING $1"; ok=2; fi; }
  need "the component: $DLL" '[ -f "$DLL" ]'
  need "FOC_SANDBOX, a portable foobar2000: ${FOC_SANDBOX:-not set}" '[ -f "$FOC_SANDBOX/foobar2000.exe" ]'
  need "FOC_TRACK, a track of three minutes or more: ${FOC_TRACK:-not set}" '[ -f "$FOC_TRACK" ]'
  need "the sandbox not running" '[ -z "$(powershell.exe -NoProfile -Command "Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like \"*$(basename "${FOC_SANDBOX:-none}")*\" } | ForEach-Object { \$_.Id }" | tr -d "\r")" ]'
  [ -n "$BASELINE" ] && need "the baseline: $BASELINE" '[ -f "$BASELINE" ]'
  echo "  (and nothing building or measuring beside it: not checked)"
  exit $ok
fi

[ -f "$DLL" ] && [ -n "$FOLDER" ] || { sed -n 2,23p "$0"; exit 2; }
mkdir -p "$FOLDER" || exit 2
OUT="$FOLDER/perf-gate-$(date +%Y%m%d-%H%M%S).txt"
for round in $(seq 1 "$ROUNDS"); do
  bash "$HERE/state_audit.sh" none "$OUT" || exit 2
  bash "$HERE/state_audit.sh" "$DLL" "$OUT" || exit 2
done
if [ -n "$BASELINE" ] && [ -f "$BASELINE" ]; then
  python -I "$GATE" "$(cygpath -m "${OUT%.txt}.tsv")" --baseline "$(cygpath -m "$BASELINE")" | tee -a "$OUT"
  exit "${PIPESTATUS[0]}"
fi
python -I "$GATE" "$(cygpath -m "${OUT%.txt}.tsv")" | tee -a "$OUT"
