#!/bin/bash -l
#SBATCH --time=10:00:00
#SBATCH --partition=gpu
#SBATCH --nodes=2
#SBATCH --gpus-per-node=4
#SBATCH --ntasks-per-node=4          # 4 GPUs so 4 verifier instances per node.
#SBATCH --exclusive
#SBATCH --mem=0
#SBATCH -A p201230
#SBATCH --qos=default
#SBATCH --export=ALL
#SBATCH --signal=B:USR1@180          # 180 s before the time limit: start no new instance (see run_parallel).
#SBATCH --output=slurm-abcrown-gpu-%j.out
#
# Runs alpha-beta-CROWN on one VNN-COMP benchmark category, following the procedure of
# the alpha-beta-CROWN VNN-COMP 2025 submission (vnncomp_scripts/prepare_instance.sh and
# run_instance.sh):
#   * prepare (untimed): warm up the parsed .vnnlib caches once, before the timed runs;
#   * run: one fresh verifier process per instance, OMP_NUM_THREADS=1, the per-benchmark
#     config chosen by vnncomp_main.py, and a second run with --TRY_CROWN only when the
#     first one crashed without writing a result (e.g. GPU out of memory).
#
# Usage (from the workflow directory):
#   sbatch run_abcrown_gpu.sh <machine.sh>              # run, or resume an unfinished campaign
#   sbatch run_abcrown_gpu.sh <machine.sh> <jobs.log>   # re-run only the instances that failed
#
# Results, in $OUTPUT_DIR (campaign/<machine>/<verifier>-<version>/):
#   summary.csv            one line per instance (result, wall time, attempt, node, GPU, ...)
#   results/<id>.txt       VNN-COMP results file (sat/unsat/timeout, + counterexample)
#   logs/<id>.log          full verifier output
#   rows/<id>.csv          the instance's line of summary.csv
#   <workflow>/            for replicability: copy of the workflow, instances.csv, this script
#                          (also used to run each instance), abcrown config, environment-<job>.txt,
#                          hardware json, jobs.log (GNU parallel), prepare.log
# <id> = <line in instances.csv>__<onnx>__<vnnlib>, e.g. 0001__medical-perturbations_0__medical-hyperrectangle_418
#
# result column of summary.csv:
#   sat / unsat            answer written by abcrown in its results file
#   timeout                abcrown stopped by itself (its --timeout) and wrote "timeout"
#   run_instance_timeout   abcrown was still running <timeout> + HARD_TIMEOUT_GRACE seconds after it started
#                          and was killed by this script (same name as in the VNN-COMP harness, 0 point
#                          like a timeout). Its log ends with the Python stacks at that moment
#                          ("Fatal Python error: Aborted"), i.e. where it was stuck.
#   error                  abcrown failed without writing a result (also after the --TRY_CROWN retry)

set -o pipefail

# I. Define the campaign to run.
VNN_VERIFIER="abcrown"
CATEGORY="safenlp_2024"
DEVICE="cuda"
VERSION="$DEVICE-$CATEGORY" # Only used to name the output directory, we do not verify the actual version of the solver.

TRY_CROWN_MODE="never"   # fallback: as VNN-COMP 2025 run_instance.sh, rerun with --TRY_CROWN only if the first
                            #           run failed without writing a result (e.g. GPU OOM);
                            # always:   always run with --TRY_CROWN (CROWN instead of alpha-CROWN, less memory);
                            # never:    never rerun.
VNNCOMP_FLAGS=()            # Extra flags of vnncomp_main.py, e.g. VNNCOMP_FLAGS=(--NOPGD).
HARD_TIMEOUT_GRACE=100       # Kill a run still alive <instance timeout> + this many seconds after it started.
PREPARE_CACHES=1            # 1: build the .vnnlib caches once, before the timed runs (like prepare_instance.sh).
MEM_PER_INSTANCE=0          # srun --mem of one instance; 0 = may use the node's memory without reserving it.
GPUS_PER_NODE=""            # Empty: detected (SLURM_GPUS_ON_NODE, else nvidia-smi). One instance runs per GPU.
ABCROWN_PYTHON="${ABCROWN_PYTHON:-/project/home/p201230/conda_base_path/miniconda3/envs/alpha-beta-crown/bin/python}"
# Starting Python from the shared file system takes about a minute (thousands of small files). If this
# archive exists (made once with `conda-pack -n alpha-beta-crown -o <it> --ignore-missing-files`), it is
# unpacked once per job on the local disk of every node, and every run uses that copy instead.
ABCROWN_PACKED_ENV="/project/home/p201230/conda_base_path/abcrown_env.tar.gz"   # "" = do not use it
ABCROWN_LOCAL_ENV="/tmp/$USER-abcrown-env"

# wall_time_s     = whole run, as measured by VNN-COMP (startup + verification + exit);
# verifier_time_s = abcrown's own "Time:" (model/spec loading + verification);
# startup_s       = launch -> start of abcrown's main() (python/torch imports, ...), +-1 s;
# jit_s           = abcrown's JIT warm-up (--precompile_jit), done before its own timer starts.
SUMMARY_HEADER="id,onnx,vnnlib,timeout,result,wall_time_s,verifier_time_s,startup_s,jit_s,attempt,exit_code,node,gpu,start_time"

die() { echo "ERROR: $*" >&2; exit 1; }

usage() {
  echo "Usage: $0 <machine.sh> [jobs.log]"
  echo "  <machine.sh>  Name of the machine running the experiments with the configuration of the environment."
  echo "  [jobs.log]    Optional: GNU parallel joblog of a previous run, to re-run only its failed instances."
}

# ---------------------------------------------------------------------------------------------
# Helpers shared by the main script and by the per-instance runs.
# ---------------------------------------------------------------------------------------------

# onnx/medical/perturbations_0.onnx -> medical-perturbations_0
slug() {
  local s=${1%.gz}
  s=${s%.onnx}; s=${s%.vnnlib}; s=${s#onnx/}; s=${s#vnnlib/}; s=${s//\//-}
  printf '%s' "${s//[^A-Za-z0-9._-]/_}"
}

instance_id() { # <line> <onnx> <vnnlib>
  printf '%0*d__%s__%s' "$IDX_WIDTH" "$1" "$(slug "$2")" "$(slug "$3")"
}

# Prints, NUL-separated, the exact command that vnncomp_main.py (the VNN-COMP entry point of
# alpha-beta-CROWN) would run for this instance, without running it: same config file, same flags.
# We run that command ourselves so that we can append a few options (ABCROWN_EXTRA_ARGS).
vnncomp_command() { # <onnx> <vnnlib> <results_file> <timeout> [vnncomp_main.py flags...]
  "$ABCROWN_PYTHON" - "$VNNCOMP_MAIN" "$CATEGORY" "$@" <<'PY'
import contextlib, io, os, runpy, shlex, sys
main = sys.argv[1]
sys.argv = [main] + sys.argv[2:]
captured = []
os.system = lambda cmd: captured.append(cmd) or 0
with contextlib.redirect_stdout(io.StringIO()):
    try:
        runpy.run_path(main, run_name="__main__")
    except SystemExit as e:
        if not captured:
            sys.exit(f"vnncomp_main.py: {e}")
if not captured:
    sys.exit("vnncomp_main.py did not produce any command")
sys.stdout.write("\0".join(shlex.split(captured[0])) + "\0")
PY
}

# Config file (.yaml) that vnncomp_main.py uses for $CATEGORY.
abcrown_config() {
  local -a cmd
  local i
  mapfile -d '' -t cmd < <(vnncomp_command dummy.onnx dummy.vnnlib dummy.txt 1)
  for ((i = 0; i + 1 < ${#cmd[@]}; i++)); do
    if [[ ${cmd[i]} == --config ]]; then
      printf '%s\n' "${cmd[i + 1]}"
      return 0
    fi
  done
  return 1
}

# Environment of the verifier, as in vnncomp_scripts/{install_tool,run_instance}.sh.
export_verifier_env() {
  export PYTHONPATH="$ABCROWN_DIR"
  export OMP_NUM_THREADS=1
  if grep -q AMD /proc/cpuinfo 2>/dev/null; then export MKL_DEBUG_CPU_TYPE=5; fi
  # Not in the VNN-COMP scripts, for diagnosis only (no effect on the results):
  export PYTHONUNBUFFERED=1   # write the output at once: a killed run loses nothing of its log;
  export PYTHONFAULTHANDLER=1 # on SIGABRT (see run_abcrown), print the stack of every Python thread;
  ulimit -c 0                 # without writing a core file.
}

# Unpacks ABCROWN_PACKED_ENV on the local disk of every node of the job (once per job, untimed)
# and switches ABCROWN_PYTHON to that copy. Nothing happens outside Slurm or without the archive.
setup_local_env() {
  [[ -n $ABCROWN_PACKED_ENV && -f $ABCROWN_PACKED_ENV && -n ${SLURM_JOB_ID:-} ]] || return 0
  echo "[$(date +%T)] Unpacking $ABCROWN_PACKED_ENV to $ABCROWN_LOCAL_ENV on every node (untimed)."
  srun --nodes="$SLURM_JOB_NUM_NODES" --ntasks="$SLURM_JOB_NUM_NODES" --ntasks-per-node=1 --exclusive bash -c \
    "rm -rf '$ABCROWN_LOCAL_ENV' && mkdir -p '$ABCROWN_LOCAL_ENV' && tar -xzf '$ABCROWN_PACKED_ENV' -C '$ABCROWN_LOCAL_ENV' && '$ABCROWN_LOCAL_ENV/bin/conda-unpack'" ||
    die "cannot unpack $ABCROWN_PACKED_ENV"
  ABCROWN_PYTHON="$ABCROWN_LOCAL_ENV/bin/python"
}

# Removes the local copies at the end of the job.
cleanup_local_env() {
  [[ $ABCROWN_PYTHON == "$ABCROWN_LOCAL_ENV"/* && -n ${SLURM_JOB_ID:-} ]] || return 0
  srun --nodes="$SLURM_JOB_NUM_NODES" --ntasks="$SLURM_JOB_NUM_NODES" --ntasks-per-node=1 --exclusive \
    rm -rf "$ABCROWN_LOCAL_ENV"
}

# Every run gets its own empty working directory: abcrown writes relative files there (e.g. the
# counterexample ./test_cex.txt, copied into the results file), which must not be shared between
# instances running at the same time. Removed at exit.
enter_private_workdir() {
  WORKDIR=$(mktemp -d "${TMPDIR:-/tmp}/abcrown.XXXXXX") || die "cannot create a working directory"
  trap 'cd / && rm -rf "$WORKDIR"' EXIT
  export TMPDIR="$WORKDIR"
  cd "$WORKDIR" || die "cannot enter $WORKDIR"
}

# One verifier run. Returns the verifier exit code (124/137: killed by the hard time limit).
# The hard limit sends SIGABRT (not SIGTERM) to abcrown and its MIP worker processes, so that each
# prints where it was (PYTHONFAULTHANDLER) before dying; SIGKILL 10 s later if still alive.
run_abcrown() { # <onnx> <vnnlib> <results_file> <timeout> <hard_limit> [vnncomp_main.py flags...]
  local onnx=$1 vnnlib=$2 results_file=$3 timeout=$4 hard_limit=$5
  shift 5
  local -a cmd
  rm -f "$results_file"
  mapfile -d '' -t cmd < <(vnncomp_command "$onnx" "$vnnlib" "$results_file" "$timeout" "$@")
  ((${#cmd[@]})) || return 2
  cmd+=("${ABCROWN_EXTRA_ARGS[@]}")
  printf '\n------------------------- COMMAND ------------------------------\n%s\n' "${cmd[*]}"
  printf -- '----------------------------------------------------------------\n\n'
  echo "[$(date '+%F %T')] launching abcrown"
  date +%s.%N > "$WORKDIR/launch_epoch"
  timeout --signal=ABRT --kill-after=10 "$hard_limit" "${cmd[@]}"
}

report_exit() { # <exit_code> <timeout> <hard_limit>
  echo "[$(date '+%F %T')] abcrown exited"
  echo "exit code: $1"
  if [[ $1 -eq 124 || $1 -eq 137 ]]; then
    echo "Killed by the hard limit: abcrown was still running ${3}s after it started" \
      "(timeout ${2}s + ${HARD_TIMEOUT_GRACE}s). The 'Fatal Python error: Aborted' stacks above show where."
  fi
}

first_line() { [[ -f $1 ]] && head -n 1 "$1" | tr -d '[:space:]'; }

# Same logic as run_instance.sh; writes ATTEMPT, EXIT_CODE and WALL_TIME to $WORKDIR/status.
verify() { # <onnx> <vnnlib> <results_file> <timeout> <hard_limit>
  local onnx=$1 vnnlib=$2 results_file=$3 timeout=$4 hard_limit=$5
  local attempt="default" exit_code t0 t1
  local -a flags=("${VNNCOMP_FLAGS[@]}")
  if [[ $TRY_CROWN_MODE == always ]]; then
    flags+=(--TRY_CROWN)
    attempt="try_crown"
  fi
  echo "Running benchmark instance in category '$CATEGORY' with onnx file '$onnx', vnnlib file '$vnnlib', results file $results_file, and timeout $timeout"
  if [[ ${CUDA_VISIBLE_DEVICES:-} == *,* ]]; then
    echo "WARNING: this instance sees several GPUs (CUDA_VISIBLE_DEVICES=$CUDA_VISIBLE_DEVICES) instead of its own one;" \
      "the instances running on this node all use the same GPU."
  fi
  t0=$(date +%s.%N)
  run_abcrown "$onnx" "$vnnlib" "$results_file" "$timeout" "$hard_limit" "${flags[@]}"
  exit_code=$?
  report_exit "$exit_code" "$timeout" "$hard_limit"
  if [[ $TRY_CROWN_MODE == fallback && $exit_code -ne 0 && $exit_code -ne 124 && $exit_code -ne 137 &&
        -z $(first_line "$results_file") ]]; then
    echo "No result after a failure: retrying with --TRY_CROWN (CROWN bounds to save memory)."
    attempt="default+try_crown"
    run_abcrown "$onnx" "$vnnlib" "$results_file" "$timeout" "$hard_limit" "${flags[@]}" --TRY_CROWN
    exit_code=$?
    report_exit "$exit_code" "$timeout" "$hard_limit"
  fi
  t1=$(date +%s.%N)
  printf 'ATTEMPT=%q\nEXIT_CODE=%q\nWALL_TIME=%q\n' "$attempt" "$exit_code" \
    "$(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.3f", b - a }')" > "$WORKDIR/status"
}

# ---------------------------------------------------------------------------------------------
# Per-instance run (executed by srun on a GPU, one per line of instances.csv).
# Exit code 0 when the instance got a result (sat/unsat/timeout/unknown/run_instance_timeout),
# 1 otherwise, so that `parallel --retry-failed` only re-runs real failures.
# ---------------------------------------------------------------------------------------------
run_instance() { # <line> <onnx> <vnnlib> <timeout>
  local line=$1 onnx=$2 vnnlib=$3 timeout=$4
  local id log results_file row hard_limit start_time result verifier_time startup jit main_start node gpu
  local ATTEMPT="none" EXIT_CODE="NA" WALL_TIME="NA"
  id=$(instance_id "$line" "$onnx" "$vnnlib")
  log="$OUTPUT_DIR/logs/$id.log"
  results_file="$OUTPUT_DIR/results/$id.txt"
  row="$OUTPUT_DIR/rows/$id.csv"
  rm -f "$log" "$results_file" "$row"

  enter_private_workdir
  export_verifier_env
  hard_limit=$(awk -v t="$timeout" -v g="$HARD_TIMEOUT_GRACE" 'BEGIN { printf "%d", t + g + 0.999 }')
  start_time=$(date -Iseconds)

  if [[ -f $DUMP_PY_PATH ]]; then
    # Same stream as before for dump.py, plus a copy in logs/.
    verify "$BENCHMARK_DIR/$onnx" "$BENCHMARK_DIR/$vnnlib" "$results_file" "$timeout" "$hard_limit" 2>&1 |
      tee -p "$log" |
      "$DUMP_PYTHON" "$DUMP_PY_PATH" "$OUTPUT_DIR" "$VNN_VERIFIER" "$onnx" "$vnnlib" "$timeout"
  else
    verify "$BENCHMARK_DIR/$onnx" "$BENCHMARK_DIR/$vnnlib" "$results_file" "$timeout" "$hard_limit" > "$log" 2>&1
  fi
  # shellcheck disable=SC1091
  [[ -f $WORKDIR/status ]] && source "$WORKDIR/status"

  result=$(first_line "$results_file")
  if [[ -z $result ]]; then
    case $EXIT_CODE in
      124 | 137) result="run_instance_timeout" ;; # killed by the hard time limit
      *) result="error" ;;
    esac
  fi
  # Time breakdown, from what abcrown prints (last attempt).
  verifier_time=$(sed -n 's/^Time: \([0-9.eE+-]*\).*/\1/p' "$log" 2>/dev/null | tail -n 1)
  jit=$(sed -n 's/^JIT kernels compiled in \([0-9.]*\)s.*/\1/p' "$log" 2>/dev/null | tail -n 1)
  main_start=$(sed -n 's/^Experiments at \(.*\) on .*/\1/p' "$log" 2>/dev/null | tail -n 1)
  if [[ -n $main_start && -f $WORKDIR/launch_epoch ]]; then
    startup=$(awk -v a="$(< "$WORKDIR/launch_epoch")" -v b="$(date -d "$main_start" +%s 2>/dev/null)" \
      'BEGIN { if (b != "") printf "%.0f", b - a }')
  fi
  node=$(hostname -s)
  gpu=${SLURM_STEP_GPUS:-${CUDA_VISIBLE_DEVICES:-NA}}
  gpu=${gpu//,/+} # several GPUs: 0+1+2+3

  printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' "$id" "$onnx" "$vnnlib" "$timeout" "$result" \
    "$WALL_TIME" "${verifier_time:-NA}" "${startup:-NA}" "${jit:-NA}" "$ATTEMPT" "$EXIT_CODE" "$node" "$gpu" \
    "$start_time" > "$row.tmp" && mv "$row.tmp" "$row"
  printf '%-20s %8ss  %-17s %s gpu%s  %s\n' "$result" "$WALL_TIME" "$ATTEMPT" "$node" "$gpu" "$id"

  case $result in
    sat | unsat | timeout | unknown | run_instance_timeout) return 0 ;;
    *) return 1 ;;
  esac
}

# ---------------------------------------------------------------------------------------------
# Preparation (executed once per Slurm job by srun on one GPU, before the timed runs).
# ---------------------------------------------------------------------------------------------
collect_environment() { # <config>
  echo "date:          $(date -Iseconds)"
  echo "slurm job:     ${SLURM_JOB_ID:-none} (${SLURM_JOB_NUM_NODES:-1} node(s): ${SLURM_JOB_NODELIST:-$(hostname -s)})"
  echo "machine:       $MACHINE"
  echo "category:      $CATEGORY"
  echo "benchmark:     $BENCHMARK_DIR"
  echo "abcrown dir:   $ABCROWN_DIR"
  echo "abcrown git:   $(git -C "$ABCROWN_DIR" describe --always --dirty --tags 2>/dev/null) ($(git -C "$ABCROWN_DIR" rev-parse HEAD 2>/dev/null))"
  echo "abcrown conf:  $1"
  echo "try_crown:     $TRY_CROWN_MODE"
  echo "vnncomp flags: ${VNNCOMP_FLAGS[*]}"
  echo "extra args:    ${ABCROWN_EXTRA_ARGS[*]}"
  echo "parallel runs: $NUM_PARALLEL, each with: ${LAUNCHER[*]:-(no srun)}"
  echo "hard limit:    instance timeout + ${HARD_TIMEOUT_GRACE}s"
  echo "GPU of this step (should be a single one): SLURM_STEP_GPUS=${SLURM_STEP_GPUS:-unset} CUDA_VISIBLE_DEVICES=${CUDA_VISIBLE_DEVICES:-unset}"
  echo "python:        $ABCROWN_PYTHON"
  "$ABCROWN_PYTHON" - <<'PY'
import importlib, platform
import torch
print(f"python {platform.python_version()}, torch {torch.__version__}, CUDA {torch.version.cuda}, "
      f"cuDNN {torch.backends.cudnn.version()}")
for name in ("gurobipy", "onnx", "onnxruntime", "numpy"):
    try:
        print(f"{name} {getattr(importlib.import_module(name), '__version__', '?')}")
    except Exception as e:
        print(f"{name}: not available ({type(e).__name__})")
PY
  nvidia-smi --query-gpu=index,name,driver_version,memory.total --format=csv 2>/dev/null
}

prepare_campaign() {
  local config
  enter_private_workdir
  export_verifier_env
  config=$(abcrown_config) || die "vnncomp_main.py has no configuration for category '$CATEGORY'"
  cp -f "$config" "$META_DIR/abcrown-config-$(basename "$config")"
  collect_environment "$config" > "$META_DIR/environment-${SLURM_JOB_ID:-local}.txt" 2>&1

  if ((!PREPARE_CACHES)) || [[ -f $META_DIR/prepare.done ]]; then
    return 0
  fi
  # A single process loads every model and .vnnlib of the campaign (abcrown csv + prepare_only mode);
  # this writes the <vnnlib>.compiled caches that the timed runs then read, like the warm-up of
  # prepare_instance.sh. (An absolute --csv_name is used as is by abcrown.)
  echo "[$(date +%T)] Building the .vnnlib caches (untimed), log: $META_DIR/prepare.log"
  cut -d, -f2- "$QUEUE_FILE" > "$META_DIR/instances.prepare.csv"
  if timeout 3600 "$ABCROWN_PYTHON" "$ABCROWN_DIR/complete_verifier/abcrown.py" --config "$config" \
      --root_path "$BENCHMARK_DIR" --csv_name "$META_DIR/instances.prepare.csv" --prepare_only \
      > "$META_DIR/prepare.log" 2>&1; then
    touch "$META_DIR/prepare.done"
  else
    echo "WARNING: preparation failed (see $META_DIR/prepare.log); instances will parse their files themselves."
  fi
}

# ---------------------------------------------------------------------------------------------
# Main script.
# ---------------------------------------------------------------------------------------------

# USR1 is sent before the time limit (#SBATCH --signal): GNU parallel then starts no new instance
# and lets the running ones finish (SIGHUP), so no instance is killed in the middle and
# summary.csv is still written. Parallel runs in the background so that the signal can be caught.
STOP_REQUESTED=0
PARALLEL_PID=""
on_time_limit() {
  STOP_REQUESTED=1
  echo "[$(date +%T)] Time limit approaching: no new instance is started, waiting for the running ones."
  if [[ -n $PARALLEL_PID ]]; then kill -HUP "$PARALLEL_PID" 2> /dev/null; fi
}

run_parallel() { # [parallel options and command...]
  local status
  ((STOP_REQUESTED)) && return 0
  parallel --joblog "$JOBLOG" -j "$NUM_PARALLEL" "$@" &
  PARALLEL_PID=$!
  wait "$PARALLEL_PID"
  status=$?
  while kill -0 "$PARALLEL_PID" 2> /dev/null; do # `wait` was interrupted by the signal.
    wait "$PARALLEL_PID"
    status=$?
  done
  PARALLEL_PID=""
  return "$status"
}

write_summary() {
  local summary="$OUTPUT_DIR/summary.csv" done_count
  {
    echo "$SUMMARY_HEADER"
    find "$OUTPUT_DIR/rows" -maxdepth 1 -name '*.csv' -print0 | sort -z | xargs -0 -r cat
  } > "$summary.tmp" && mv "$summary.tmp" "$summary"
  done_count=$(($(wc -l < "$summary") - 1))
  echo
  echo "[$(date +%T)] $done_count/$TOTAL instances done -> $summary"
  awk -F, 'NR > 1 { n[$5]++ } END { for (r in n) printf "  %-20s %d\n", r, n[r] }' "$summary" | sort
  if ((done_count < TOTAL)); then
    echo "Campaign not finished: submit the same command again to resume it."
  fi
}

# Per-instance and preparation modes (the script calls itself through srun).
case "${1:-}" in
  --instance)
    # shellcheck disable=SC1090
    source "$2" || exit 1
    shift 2
    run_instance "$@"
    exit $?
    ;;
  --prepare)
    # shellcheck disable=SC1090
    source "$2" || exit 1
    prepare_campaign
    exit $?
    ;;
esac

if [[ -z ${1:-} ]]; then
  usage
  exit 1
fi
trap on_time_limit USR1

# Shortcuts of paths to benchmarking directories (the job starts in the directory where sbatch was called).
VNN_WORKFLOW_PATH=$(realpath "${SLURM_SUBMIT_DIR:-$PWD}")
# shellcheck disable=SC2034 # may be used by <machine.sh>
BENCHMARKING_DIR_PATH="$VNN_WORKFLOW_PATH/.."
BENCHMARKS_DIR_PATH=$(realpath "$VNN_WORKFLOW_PATH/../..")

# Configure the environment.
MACHINE=$(basename "$1" ".sh")
# shellcheck disable=SC1090
source "$1" || die "cannot source $1"
# shellcheck disable=SC1091
source "${BENCHMARKS_DIR_PATH}/../pybench/bin/activate" || die "cannot activate pybench"
command -v parallel > /dev/null || die "GNU parallel not found"

# II. Prepare the paths, resources and output directory.
ABCROWN_DIR=$(realpath "$VNN_WORKFLOW_PATH/../../../../../alpha-beta-CROWN")
VNNCOMP_MAIN="$ABCROWN_DIR/complete_verifier/vnncomp_main.py"
BENCHMARK_DIR="$BENCHMARKS_DIR_PATH/data/vnncomp2025_benchmarks/benchmarks/$CATEGORY"
INSTANCES_PATH="$BENCHMARK_DIR/instances.csv"
OUTPUT_DIR="$BENCHMARKS_DIR_PATH/campaign/$MACHINE/$VNN_VERIFIER-$VERSION"
META_DIR="$OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")"
ENV_FILE="$META_DIR/campaign.env"
WORKER="$META_DIR/run_abcrown_gpu.sh"
QUEUE_FILE="$META_DIR/instances.queue.csv"
DUMP_PY_PATH="$VNN_WORKFLOW_PATH/dump.py"
DUMP_PYTHON=$(command -v python3)

[[ -x $ABCROWN_PYTHON ]] || die "python of alpha-beta-CROWN not found: $ABCROWN_PYTHON"
[[ -f $VNNCOMP_MAIN ]] || die "vnncomp_main.py not found: $VNNCOMP_MAIN"
[[ -f $INSTANCES_PATH ]] || die "instances.csv not found: $INSTANCES_PATH"
ABCROWN_CONFIG=$(abcrown_config) || die "vnncomp_main.py has no configuration for category '$CATEGORY'"

# If we are on the HPC, each instance runs in its own srun step with one GPU and its share of the
# node's CPUs. Steps are cleaned up by Slurm when they end (no leftover processes, as the
# `killall python` of prepare_instance.sh).
if [[ -n ${SLURM_JOB_ID:-} ]]; then
  if [[ -z $GPUS_PER_NODE ]]; then
    GPUS_PER_NODE=${SLURM_GPUS_ON_NODE:-${SLURM_GPUS_PER_NODE:-}}
    GPUS_PER_NODE=${GPUS_PER_NODE##*:} # "a100:4" -> 4
    if ! [[ $GPUS_PER_NODE =~ ^[1-9][0-9]*$ ]]; then
      GPUS_PER_NODE=$(nvidia-smi -L 2> /dev/null | grep -c '^GPU')
    fi
    ((GPUS_PER_NODE >= 1)) || die "cannot detect the number of GPUs per node: set GPUS_PER_NODE"
  fi
  VISIBLE_GPUS=$(nvidia-smi -L 2> /dev/null | grep -c '^GPU')
  if ((VISIBLE_GPUS > 0 && VISIBLE_GPUS != GPUS_PER_NODE)); then
    echo "WARNING: GPUS_PER_NODE=$GPUS_PER_NODE but nvidia-smi shows $VISIBLE_GPUS GPUs on $(hostname -s)."
  fi
  CPUS_PER_INSTANCE=$((${SLURM_CPUS_ON_NODE:-$(nproc)} / GPUS_PER_NODE))
  ((CPUS_PER_INSTANCE >= 1)) || CPUS_PER_INSTANCE=1
  NUM_PARALLEL=$((${SLURM_JOB_NUM_NODES:-1} * GPUS_PER_NODE)) # One instance per GPU.
  # srun also reads the GPU request of the job from the environment (SLURM_GPUS_PER_NODE=4 is taken
  # as --gpus-per-node=4, on top of --gpus-per-task=1): an instance would then get, or wait for, all
  # the GPUs of a node. Remove it so that every instance asks for exactly one GPU.
  unset SLURM_GPUS SLURM_GPUS_PER_NODE SLURM_GPUS_PER_SOCKET SLURM_GPUS_PER_TASK SLURM_TRES_PER_TASK SLURM_GRES
  LAUNCHER=(srun --exclusive --nodes=1 --ntasks=1 --cpus-per-task="$CPUS_PER_INSTANCE" --gpus-per-task=1
            --mem="$MEM_PER_INSTANCE" --cpu-bind=cores)
else
  CPUS_PER_INSTANCE=$(nproc)
  NUM_PARALLEL=1
  LAUNCHER=()
fi

# Run the verifier from a local copy of its environment (also for the re-runs of section III).
setup_local_env

# The MIP solver (e.g. complete_verifier: mip for safenlp) starts by default one process per CPU of
# the whole node (multiprocessing.cpu_count() ignores the Slurm allocation): use only our share.
ABCROWN_EXTRA_ARGS=(--mip_multi_proc "$CPUS_PER_INSTANCE" --mip_threads 1)

mkdir -p "$META_DIR" "$OUTPUT_DIR"/{logs,results,rows} || die "cannot create $OUTPUT_DIR"

# Instances, one per line: <line in instances.csv>,<onnx>,<vnnlib>,<timeout> (blank lines,
# spaces and CR removed). Deterministic, so that `parallel --resume` skips the instances already done.
awk -F, -v OFS=, '{ sub(/\r$/, "") }
  /^[[:space:]]*$/ { next }
  { for (i = 1; i <= NF; i++) gsub(/^[[:space:]]+|[[:space:]]+$/, "", $i); print NR, $1, $2, $3 }' \
  "$INSTANCES_PATH" > "$QUEUE_FILE"
TOTAL=$(wc -l < "$QUEUE_FILE")
IDX_WIDTH=$(awk 'END { print NR }' "$INSTANCES_PATH")
IDX_WIDTH=$((${#IDX_WIDTH} > 4 ? ${#IDX_WIDTH} : 4))

# III. Re-run the failed instances of a previous run (same commands as recorded in the joblog).
if [[ -n ${2:-} ]]; then
  JOBLOG=$(realpath "$2")
  [[ -f $JOBLOG ]] || die "joblog not found: $JOBLOG"
  echo "[$(date +%T)] Re-running the failed instances of $JOBLOG ($NUM_PARALLEL in parallel)."
  run_parallel --retry-failed
  cleanup_local_env
  write_summary
  exit 0
fi

# IV. For replicability, keep the workflow, the instances, this exact script (also used to run
# every instance) and the settings of the campaign.
cp -r "$VNN_WORKFLOW_PATH" "$OUTPUT_DIR/"
cp "$INSTANCES_PATH" "$META_DIR/"
cp "$0" "$WORKER.tmp" && mv "$WORKER.tmp" "$WORKER"
lshw -json > "$META_DIR/hardware-$MACHINE.json" 2> /dev/null
JOBLOG="$META_DIR/jobs.log"

{
  echo "# Settings of the campaign, written by run_abcrown_gpu.sh; read by every instance."
  declare -p VNN_VERIFIER CATEGORY MACHINE OUTPUT_DIR META_DIR BENCHMARK_DIR INSTANCES_PATH ABCROWN_DIR \
    ABCROWN_PYTHON VNNCOMP_MAIN TRY_CROWN_MODE VNNCOMP_FLAGS ABCROWN_EXTRA_ARGS HARD_TIMEOUT_GRACE \
    PREPARE_CACHES QUEUE_FILE DUMP_PY_PATH DUMP_PYTHON IDX_WIDTH TOTAL NUM_PARALLEL LAUNCHER |
    sed 's/^declare /declare -g /'
} > "$ENV_FILE"

echo "[$(date +%T)] $VNN_VERIFIER on $CATEGORY ($TOTAL instances, config $(basename "$ABCROWN_CONFIG"))"
echo "  $NUM_PARALLEL instances in parallel (${SLURM_JOB_NUM_NODES:-1} node(s) x ${GPUS_PER_NODE:-1} GPU(s))," \
  "$CPUS_PER_INSTANCE CPUs + 1 GPU each, try_crown=$TRY_CROWN_MODE, hard limit = timeout + ${HARD_TIMEOUT_GRACE}s"
echo "  output: $OUTPUT_DIR"

# V. Preparation: environment description and cache warm-up (untimed).
"${LAUNCHER[@]}" bash "$WORKER" --prepare "$ENV_FILE" || echo "WARNING: preparation step failed."

# VI. Run the experiments in parallel: one srun step (1 GPU) per instance.
# Rerun this script to resume an unfinished campaign (instances already in jobs.log are skipped).
echo "[$(date +%T)] Running the instances."
run_parallel --resume --colsep ',' --no-run-if-empty \
  "${LAUNCHER[@]}" bash "$WORKER" --instance "$ENV_FILE" '{1}' '{2}' '{3}' '{4}' :::: "$QUEUE_FILE"
cleanup_local_env
write_summary
