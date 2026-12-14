#!/bin/bash
# Runs PyRAT on one VNN-COMP instance, following PyRAT's VNN-COMP 2025 scripts:
#   prepare_instance.sh: main.pyc --read parsing_only ...
#   run_instance.sh:     main.pyc --read from_pickle ... --log_dir D --log_name temp --log_counter vnnlib
#                        add_result.pyc D/temp RESULTS_FILE
# and records what make_summary.py needs in <OUTPUT_DIR>/instances/<name>/.
#
# Usage: run_instance_pyrat.sh <campaign.env> <idx> <onnx> <vnnlib> <timeout>
#   onnx and vnnlib are relative to BENCH_DIR, as in instances.csv.
# Exit code: 0 for sat/unsat/timeout/unknown, 1 when PyRAT crashed (so `parallel --retry-failed` only retries crashes).

set -u
source "$1"
# PyRAT reads the git commit of the current directory when saving its result (see run.sh).
[ -n "${PYRAT_GIT_DIR:-}" ] && export GIT_DIR="$PYRAT_GIT_DIR"
IDX="$2"
ONNX_REL=$(printf '%s' "$3" | tr -d '[:space:]')
VNNLIB_REL=$(printf '%s' "$4" | tr -d '[:space:]')
T=$(printf '%s' "$5" | tr -d '[:space:]')

ONNX="$BENCH_DIR/$ONNX_REL"
VNNLIB="$BENCH_DIR/$VNNLIB_REL"
NAME="$(printf '%04d' "$IDX")_$(basename "$ONNX_REL" .onnx)__$(basename "$VNNLIB_REL" .vnnlib)"
INST_DIR="$OUTPUT_DIR/instances/$NAME"
STATUS="$INST_DIR/status.txt"

# Start from a clean directory (also needed on retries: PyRAT aborts if its log directory already exists).
rm -rf "$INST_DIR"
mkdir -p "$INST_DIR"
cd "$INST_DIR" || exit 1   # PyRAT writes its parsed pickle to ./parsed/

record() { printf '%s=%s\n' "$1" "$2" >> "$STATUS"; }
now() { date +%s.%N; }
elapsed() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.3f", b - a }'; }

record idx "$IDX"
record category "$CATEGORY"
record onnx "$ONNX_REL"
record vnnlib "$VNNLIB_REL"
record timeout "$T"
record host "$(hostname)"
record gpu "${CUDA_VISIBLE_DEVICES:-}"

for f in "$ONNX" "$VNNLIB"; do
  if [ ! -f "$f" ]; then
    record note "missing input file $f"
    record run_exit_code -1
    exit 1
  fi
done

# 1. Parsing (VNN-COMP prepare_instance.sh). Not counted in wall_time.
READ_ARGS=()
if [ "$PREPARE" = "1" ]; then
  t0=$(now)
  timeout --kill-after=30 "$PREPARE_TIMEOUT" \
    "$CONDA_PYTHON" "$PYRAT_MAIN" --read parsing_only \
      --model_path "$ONNX" --property_path "$VNNLIB" --config "$PYRAT_CONFIG" \
    > prepare.log 2>&1
  prep_rc=$?
  record prepare_exit_code "$prep_rc"
  record prepare_time "$(elapsed "$t0" "$(now)")"
  if [ "$prep_rc" -eq 0 ]; then
    READ_ARGS=(--read from_pickle)
  else
    record note "parsing step failed (exit $prep_rc), PyRAT parsed the files itself during the run"
  fi
fi

# 2. Verification (VNN-COMP run_instance.sh), killed after timeout + TIMEOUT_SLACK seconds.
LOG_DIR="$INST_DIR/pyrat_log"
HARD_LIMIT=$(awk -v t="$T" -v s="$TIMEOUT_SLACK" 'BEGIN { printf "%.0f", t + s }')
t0=$(now)
timeout --kill-after=30 "$HARD_LIMIT" \
  "$CONDA_PYTHON" "$PYRAT_MAIN" ${READ_ARGS[@]+"${READ_ARGS[@]}"} \
    --model_path "$ONNX" --property_path "$VNNLIB" --timeout "$T" --config "$PYRAT_CONFIG" \
    --log_dir "$LOG_DIR" --log_name temp --log_counter vnnlib \
  > run.log 2>&1
run_rc=$?
record wall_time "$(elapsed "$t0" "$(now)")"
record run_exit_code "$run_rc"

# 3. Convert PyRAT's output to the VNN-COMP result format.
# add_result.pyc deletes LOG_DIR/temp, so keep a copy of the useful files first.
for f in analysis_result.txt config.ini counter_example.vnnlib; do
  [ -f "$LOG_DIR/temp/$f" ] && cp "$LOG_DIR/temp/$f" "$INST_DIR/"
done
"$CONDA_PYTHON" "$PYRAT_ADD_RESULT" "$LOG_DIR/temp" "$INST_DIR/result.txt" > add_result.log 2>&1
record add_result_exit_code "$?"

rm -rf "$LOG_DIR"
[ "$KEEP_PICKLE" = "1" ] || rm -rf "$INST_DIR/parsed"
record done 1

# 124: killed by `timeout`; 137: killed by SIGKILL after --kill-after.
case "$run_rc" in
  0|124|137) exit 0 ;;
  *) exit 1 ;;
esac
