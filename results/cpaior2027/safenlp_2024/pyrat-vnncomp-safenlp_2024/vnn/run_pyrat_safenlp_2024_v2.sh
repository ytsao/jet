#!/bin/bash -l
#SBATCH --time=10:00:00
#SBATCH --partition=gpu
#SBATCH --gpus-per-node=4
#SBATCH --nodes=2
#SBATCH --exclusive
#SBATCH --ntasks-per-node=4 # 4 GPUs so 4 tasks per nodes.
#SBATCH --mem=0
#SBATCH -A p201230
#SBATCH --qos=default
#SBATCH --export=ALL
#SBATCH --output=slurm-pyrat-gpu.out

# Runs PyRAT on one VNN-COMP 2025 category the same way as PyRAT's own VNN-COMP scripts
# (prepare_instance.sh: --read parsing_only, run_instance.sh: --read from_pickle + add_result.pyc),
# with an outer `timeout` that leaves some slack, and writes summary.csv at the end.
#
# Usage (from this directory):
#   sbatch run.sh <machine.sh>                  # run the campaign
#   sbatch run.sh <machine.sh> <path/jobs.log>  # retry the jobs that failed (crashes), then rebuild summary.csv
# Rerunning the first form resumes: jobs already in jobs.log are skipped.

# Shortcuts of paths to benchmarking directories.
VNN_WORKFLOW_PATH=$(dirname $(realpath "run.sh"))
BENCHMARKING_DIR_PATH="$VNN_WORKFLOW_PATH/.."
BENCHMARKS_DIR_PATH="$VNN_WORKFLOW_PATH/../.."

# Configure the environment.
if [ -z "$1" ]; then
  echo "Usage: $0 <machine.sh> [jobs.log to retry]"
  echo "  Name of the machine running the experiments with the configuration of the environment."
  exit 1
fi
source $1
source ${BENCHMARKS_DIR_PATH}/../pybench/bin/activate
unset SLURM_GPUS SLURM_GPUS_PER_NODE SLURM_GPUS_PER_SOCKET SLURM_GPUS_PER_TASK SLURM_TRES_PER_TASK SLURM_GRES

# Loading the conda environment (torch, ...) from the shared file system takes about a minute per Python start.
# If PACKED_ENV exists (made once with `conda pack -n pyrat -o <PACKED_ENV>`), it is unpacked to the local
# disk of every node at the start of the job, and PyRAT runs from there.
setup_local_env() {
  [ -f "$PACKED_ENV" ] || return 0
  [ -n "${SLURM_JOB_NODELIST}" ] || return 0
  echo "Unpacking $PACKED_ENV to $LOCAL_ENV on every node..."
  srun --nodes="$SLURM_JOB_NUM_NODES" --ntasks="$SLURM_JOB_NUM_NODES" --ntasks-per-node=1 --exclusive bash -c \
    "rm -rf '$LOCAL_ENV' && mkdir -p '$LOCAL_ENV' && tar -xzf '$PACKED_ENV' -C '$LOCAL_ENV' && '$LOCAL_ENV/bin/conda-unpack'" || exit 1
  CONDA_PYTHON="$LOCAL_ENV/bin/python"
}
cleanup_local_env() {
  [ -f "$PACKED_ENV" ] && [ -n "${SLURM_JOB_NODELIST}" ] || return 0
  srun --nodes="$SLURM_JOB_NUM_NODES" --ntasks="$SLURM_JOB_NUM_NODES" --ntasks-per-node=1 --exclusive rm -rf "$LOCAL_ENV"
}

# If it has a second argument, we retry the jobs that failed on a previous run, then rebuild summary.csv.
# Timeouts are not failures (exit code 0); only crashes are retried.
if [ -n "$2" ]; then
  source "$(dirname "$(realpath "$2")")/campaign.env"
  setup_local_env
  parallel --retry-failed --joblog "$2"
  cleanup_local_env
  python3 "$CAMPAIGN_SCRIPTS/make_summary.py" "$OUTPUT_DIR" "$INSTANCES_PATH"
  exit 0
fi

# I. Define the campaign to run.
VNN_VERIFIER="pyrat"
CATEGORY="safenlp_2024"
DEVICE="vnncomp"
VERSION="$DEVICE-$CATEGORY" # Note that this is only for the naming of the output directory, we do not verify the actual version of the solver.
CORES=1 # The number of cores used on the node.
MACHINE=$(basename "$1" ".sh")
BENCH_DIR="$BENCHMARKS_DIR_PATH/data/vnncomp2025_benchmarks/benchmarks/$CATEGORY"
INSTANCES_PATH="$BENCH_DIR/instances.csv"

# Time limits.
TIMEOUT_SLACK=300      # Seconds added to each instance timeout before the outer `timeout` kills PyRAT.
PREPARE=1             # 1: parse first with --read parsing_only (like VNN-COMP prepare_instance.sh), not counted in wall_time_s.
PREPARE_TIMEOUT=600   # Seconds allowed for the parsing step.
KEEP_PICKLE=0         # 1: keep the parsed .pyrat pickle of each instance.

# II. Prepare the command lines and output directory.
CONDA_PYTHON="/project/home/p201230/conda_base_path/miniconda3/envs/pyrat/bin/python"
PACKED_ENV="/project/home/p201230/conda_base_path/pyrat_env.tar.gz" # Optional, see setup_local_env above.
LOCAL_ENV="/tmp/$USER-pyrat-env"
setup_local_env
PYRAT_ROOT=$(realpath "$VNN_WORKFLOW_PATH/../../../../../pyrat")
PYRAT_MAIN="$PYRAT_ROOT/pyrat/main.pyc"
PYRAT_ADD_RESULT="$PYRAT_ROOT/add_result.pyc"   # In the repository root, not in pyrat/pyrat/.
PYRAT_CONFIG="$PYRAT_ROOT/vnn_config/$CATEGORY.ini"
OUTPUT_DIR="$BENCHMARKS_DIR_PATH/campaign/$MACHINE/$VNN_VERIFIER-$VERSION"
CAMPAIGN_SCRIPTS="$OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")"
mkdir -p "$OUTPUT_DIR"

for f in "$CONDA_PYTHON" "$PYRAT_MAIN" "$PYRAT_ADD_RESULT" "$PYRAT_CONFIG" "$INSTANCES_PATH"; do
  if [ ! -e "$f" ]; then
    echo "Error: $f not found."
    exit 1
  fi
done

# When PyRAT saves its result it looks up the git commit of the current directory (GitPython) and crashes
# with InvalidGitRepositoryError outside a git repository. We point it to PyRAT's own clone with GIT_DIR.
PYRAT_GIT_DIR=$(cd "$PYRAT_ROOT" && git rev-parse --git-dir 2> /dev/null)
if [ -n "$PYRAT_GIT_DIR" ]; then
  PYRAT_GIT_DIR=$(cd "$PYRAT_ROOT" && realpath "$PYRAT_GIT_DIR")
else
  echo "Warning: $PYRAT_ROOT is not a git clone; PyRAT may crash when saving its results."
fi

# If we are on the HPC, we encapsulate the command in a srun command to reserve the resources needed.
if [ -n "${SLURM_JOB_NODELIST}" ]; then
  SRUN_COMMAND="srun --exclusive --cpus-per-task=$CORES --gpus-per-task=1 --nodes=1 --ntasks=1 --cpu-bind=verbose"
  NUM_PARALLEL_EXPERIMENTS=$((SLURM_JOB_NUM_NODES * 4)) # How many experiments are we running in parallel? One per GPU per default.
else
  SRUN_COMMAND=""
  NUM_PARALLEL_EXPERIMENTS=1
fi

# Worst case if every instance times out: compare it with #SBATCH --time (parsing time not included).
awk -F',' -v slack="$TIMEOUT_SLACK" -v p="$NUM_PARALLEL_EXPERIMENTS" \
  'NF >= 3 { s += $3 + slack; n++ } END { printf "%d instances, worst case %.1f h with %d in parallel\n", n, s / 3600 / p, p }' \
  "$INSTANCES_PATH"

# For replicability.
cp -r "$VNN_WORKFLOW_PATH" "$OUTPUT_DIR/"
cp "$INSTANCES_PATH" "$CAMPAIGN_SCRIPTS/"
cp "$PYRAT_CONFIG" "$CAMPAIGN_SCRIPTS/"

# Store the description of the hardware on which this campaign is run.
lshw -json > "$CAMPAIGN_SCRIPTS/hardware-$MACHINE.json" 2> /dev/null

# Some VNN-COMP benchmarks are shipped as .onnx.gz / .vnnlib.gz: decompress the missing ones once (originals are kept).
find "$BENCH_DIR" -name '*.gz' -print0 | while IFS= read -r -d '' gz; do
  [ -f "${gz%.gz}" ] || gunzip -k "$gz"
done

# Everything run_instance_pyrat.sh and the retry mode need, so that the commands in jobs.log are self-contained.
for var in VNN_VERIFIER CATEGORY VERSION BENCH_DIR INSTANCES_PATH OUTPUT_DIR CAMPAIGN_SCRIPTS \
           CONDA_PYTHON PYRAT_ROOT PYRAT_MAIN PYRAT_ADD_RESULT PYRAT_CONFIG PYRAT_GIT_DIR \
           TIMEOUT_SLACK PREPARE PREPARE_TIMEOUT KEEP_PICKLE PACKED_ENV LOCAL_ENV; do
  printf 'export %s=%q\n' "$var" "${!var}"
done > "$CAMPAIGN_SCRIPTS/campaign.env"

# III. Run the experiments in parallel.
# `parallel` spawns one `srun` per instance (one line of instances.csv: onnx, vnnlib, timeout),
# which runs run_instance_pyrat.sh with the right resources.
COMMANDS_LOG="$CAMPAIGN_SCRIPTS/jobs.log"
parallel --verbose --no-run-if-empty -k --colsep ',' -j $NUM_PARALLEL_EXPERIMENTS --resume --joblog "$COMMANDS_LOG" \
  $SRUN_COMMAND bash "$CAMPAIGN_SCRIPTS/run_instance_pyrat.sh" "$CAMPAIGN_SCRIPTS/campaign.env" {#} {1} {2} {3} \
  :::: "$INSTANCES_PATH"
cleanup_local_env

# IV. Collect the results.
python3 "$CAMPAIGN_SCRIPTS/make_summary.py" "$OUTPUT_DIR" "$INSTANCES_PATH"
