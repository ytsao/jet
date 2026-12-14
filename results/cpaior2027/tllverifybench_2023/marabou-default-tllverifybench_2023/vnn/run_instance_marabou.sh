#!/bin/bash
# Runs Marabou on one VNN-COMP instance (the C++ binary parses the .onnx network and the .vnnlib property itself)
# and records what make_summary.py needs in <OUTPUT_DIR>/instances/<name>/:
#   run.log                Marabou's output (with the counterexample when sat)
#   marabou_summary.txt    Marabou's --summary-file: <result> <seconds> <visited states> <avg pivot time>
#   result.txt             VNN-COMP result format: sat + counterexample / unsat / timeout / unknown / error
#   status.txt             timings and exit codes
#
# Usage: run_instance_marabou.sh <campaign.env> <idx> <onnx> <vnnlib> <timeout>
#   onnx and vnnlib are relative to BENCH_DIR, as in instances.csv.
# Exit code: 0 for sat/unsat/timeout/unknown, 1 when Marabou crashed (so `parallel --retry-failed` only retries crashes).

set -u
source "$1"
IDX="$2"
ONNX_REL=$(printf '%s' "$3" | tr -d '[:space:]')
VNNLIB_REL=$(printf '%s' "$4" | tr -d '[:space:]')
T=$(printf '%s' "$5" | tr -d '[:space:]')

ONNX="$BENCH_DIR/$ONNX_REL"
VNNLIB="$BENCH_DIR/$VNNLIB_REL"
NAME="$(printf '%04d' "$IDX")_$(basename "$ONNX_REL" .onnx)__$(basename "$VNNLIB_REL" .vnnlib)"
INST_DIR="$OUTPUT_DIR/instances/$NAME"
STATUS="$INST_DIR/status.txt"

# Start from a clean directory (also on retries).
rm -rf "$INST_DIR"
mkdir -p "$INST_DIR"
cd "$INST_DIR" || exit 1

record() { printf '%s=%s\n' "$1" "$2" >> "$STATUS"; }
now() { date +%s.%N; }
elapsed() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.3f", b - a }'; }

record idx "$IDX"
record category "$CATEGORY"
record onnx "$ONNX_REL"
record vnnlib "$VNNLIB_REL"
record timeout "$T"
record host "$(hostname)"
record cores "$CORES"

for f in "$ONNX" "$VNNLIB"; do
  if [ ! -f "$f" ]; then
    record note "missing input file $f"
    record run_exit_code -1
    exit 1
  fi
done

# Keep BLAS/OpenMP from using more threads than the cores reserved for this run.
export OMP_NUM_THREADS="$CORES" OPENBLAS_NUM_THREADS="$CORES"

# Marabou's --timeout is a whole number of seconds (0 would mean no limit).
MARABOU_TIMEOUT=$(awk -v t="$T" 'BEGIN { c = int(t); if (c < t) c++; if (c < 1) c = 1; print c }')
HARD_LIMIT=$(awk -v t="$T" -v s="$TIMEOUT_SLACK" 'BEGIN { printf "%.0f", t + s }')
record hard_limit "$HARD_LIMIT"
read -r -a OPTIONS <<< "$MARABOU_OPTIONS"

t0=$(now)
timeout --kill-after=30 "$HARD_LIMIT" \
  "$MARABOU_BIN" "$ONNX" "$VNNLIB" --timeout "$MARABOU_TIMEOUT" \
    --summary-file "$INST_DIR/marabou_summary.txt" ${OPTIONS[@]+"${OPTIONS[@]}"} \
  > run.log 2>&1
run_rc=$?
record wall_time "$(elapsed "$t0" "$(now)")"
record run_exit_code "$run_rc"

# Convert Marabou's answer to the VNN-COMP result format.
verdict=$(awk 'NR == 1 { print $1 }' marabou_summary.txt 2> /dev/null)
record marabou_result "$verdict"
case "$verdict" in
  sat)
    {
      echo "sat"
      # Marabou prints "Input assignment:" then "\tx<i> = <v>" lines, and "Output:" then "\ty<i> = <v>" lines.
      awk '
        /^Input assignment:/ { kind = "X"; next }
        /^Output:/           { kind = "Y"; next }
        /^[ \t]*$/           { next }
        kind != "" && $1 ~ /^[xy][0-9]+$/ && $2 == "=" { pairs[n++] = "(" kind "_" substr($1, 2) " " $3 ")"; next }
        { kind = "" }
        END {
          if (n == 0) exit
          for (i = 0; i < n; i++) printf "%s%s", (i == 0 ? "(" : "\n "), pairs[i]
          print ")"
        }' run.log
    } > result.txt ;;
  unsat)   echo "unsat" > result.txt ;;
  TIMEOUT) echo "timeout" > result.txt ;;
  UNKNOWN) echo "unknown" > result.txt ;;
  "")      ;;  # No summary file: Marabou crashed or was killed.
  *)       echo "error" > result.txt ;;  # ERROR, NOT_DONE, QUIT_REQUESTED
esac
record done 1

# 124: killed by `timeout`; 137: killed by SIGKILL (after --kill-after, or by the out-of-memory killer).
case "$run_rc" in
  0|124|137) exit 0 ;;
  *) exit 1 ;;
esac
