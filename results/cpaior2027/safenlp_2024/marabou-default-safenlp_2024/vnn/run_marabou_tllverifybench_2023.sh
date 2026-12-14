#!/bin/bash -l
#SBATCH --time=16:00:00
#SBATCH --partition=batch
#SBATCH --nodes=2
#SBATCH --exclusive
#SBATCH --ntasks-per-node=4 # Marabou runs in parallel on each node (one per task); raise it to use more of the node's cores.
#SBATCH --mem=0
#SBATCH --qos=normal
#SBATCH --export=ALL
#SBATCH --output=slurm-marabou-cpu.out

# Runs Marabou (C++ binary, network .onnx + property .vnnlib) on one VNN-COMP 2025 category,
# with an outer `timeout` that leaves some slack, and writes summary.csv at the end.
#
# Usage (from this directory):
#   sbatch run.sh <machine.sh>                  # run the campaign
#   sbatch run.sh <machine.sh> <path/jobs.log>  # retry the jobs that failed (crashes), then rebuild summary.csv
# If the experiments were not complete, you can simply rerun the first form: parallel skips the jobs already done.
# Put the `module load` lines Marabou needs (GNU parallel, Gurobi if Marabou was built with it, ...) in <machine.sh>.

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

# If it has a second argument, we retry the jobs that failed on a previous run, then rebuild summary.csv.
# Timeouts are not failures (exit code 0); only crashes are retried.
if [ -n "$2" ]; then
  parallel --retry-failed --joblog "$2"
  source "$(dirname "$(realpath "$2")")/campaign.env"
  python3 "$CAMPAIGN_SCRIPTS/make_summary.py" "$OUTPUT_DIR" "$INSTANCES_PATH"
  exit 0
fi

# I. Define the campaign to run.
VNN_VERIFIER="marabou"
CATEGORY="tllverifybench_2023"
DEVICE="default"
VERSION="$DEVICE-$CATEGORY" # Note that this is only for the naming of the output directory, we do not verify the actual version of the solver.
CORES=1 # The number of cores used by each Marabou run (raise it together with "--snc --num-workers" below).
MACHINE=$(basename "$1" ".sh")
BENCH_DIR="$BENCHMARKS_DIR_PATH/data/vnncomp2025_benchmarks/benchmarks/$CATEGORY"
INSTANCES_PATH="$BENCH_DIR/instances.csv" # Its onnx and vnnlib paths are relative to BENCH_DIR.

# Time and memory limits.
TIMEOUT_SLACK=60 # Seconds added to each instance timeout before the outer `timeout` kills Marabou.
MEM_PER_RUN=""   # Memory limit of each run, e.g. "100G"; empty means no limit (runs share the memory of the node).

# Marabou options added to every run (besides the network, the property, --timeout and --summary-file).
# Examples: "--snc --num-workers $CORES" (split-and-conquer on the reserved cores), "--milp" (needs Gurobi).
MARABOU_OPTIONS="--verbosity 1"

# II. Prepare the command lines and output directory.
MARABOU_ROOT=$(realpath "$VNN_WORKFLOW_PATH/../../../../../Marabou")
MARABOU_BIN="$MARABOU_ROOT/build/Marabou"
OUTPUT_DIR="$BENCHMARKS_DIR_PATH/campaign/$MACHINE/$VNN_VERIFIER-$VERSION"
CAMPAIGN_SCRIPTS="$OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")"
mkdir -p "$OUTPUT_DIR"

for f in "$MARABOU_BIN" "$INSTANCES_PATH"; do
  if [ ! -e "$f" ]; then
    echo "Error: $f not found."
    exit 1
  fi
done

# Fail early if the binary cannot start here (e.g. a shared library such as Gurobi is not loaded).
if ! "$MARABOU_BIN" --version > /dev/null 2>&1; then
  echo "Error: $MARABOU_BIN --version failed on $(hostname); check the modules loaded in $1:"
  "$MARABOU_BIN" --version
  exit 1
fi
# A Debug build is much slower than a Release build and should not be used for experiments.
BUILD_TYPE=$(grep -s '^CMAKE_BUILD_TYPE:' "$(dirname "$MARABOU_BIN")/CMakeCache.txt" | cut -d= -f2)
if [ "$BUILD_TYPE" != "Release" ]; then
  echo "Warning: Marabou was built with CMAKE_BUILD_TYPE='$BUILD_TYPE'; rebuild with -DCMAKE_BUILD_TYPE=Release for experiments."
fi

# If we are on the HPC, we encapsulate the command in a srun command to reserve the resources needed.
# (No --gpus-per-task: the cpu partition has no GPUs.)
if [ -n "${SLURM_JOB_NODELIST}" ]; then
  SRUN_COMMAND="srun --exclusive --cpus-per-task=$CORES --nodes=1 --ntasks=1 --cpu-bind=verbose"
  [ -n "$MEM_PER_RUN" ] && SRUN_COMMAND="$SRUN_COMMAND --mem=$MEM_PER_RUN"
  NUM_PARALLEL_EXPERIMENTS=$((SLURM_JOB_NUM_NODES * ${SLURM_NTASKS_PER_NODE:-4})) # One experiment per task.
else
  SRUN_COMMAND=""
  NUM_PARALLEL_EXPERIMENTS=1
fi

# Worst case if every instance times out: compare it with #SBATCH --time.
awk -F',' -v slack="$TIMEOUT_SLACK" -v p="$NUM_PARALLEL_EXPERIMENTS" \
  'NF >= 3 { s += $3 + slack; n++ } END { printf "%d instances, worst case %.1f h with %d in parallel\n", n, s / 3600 / p, p }' \
  "$INSTANCES_PATH"

# For replicability.
cp -r "$VNN_WORKFLOW_PATH" "$OUTPUT_DIR/"
cp "$INSTANCES_PATH" "$CAMPAIGN_SCRIPTS/"
"$MARABOU_BIN" --version > "$CAMPAIGN_SCRIPTS/marabou-version.txt" 2>&1
git -C "$MARABOU_ROOT" rev-parse HEAD >> "$CAMPAIGN_SCRIPTS/marabou-version.txt" 2> /dev/null

# Store the description of the hardware on which this campaign is run.
lshw -json > "$CAMPAIGN_SCRIPTS/hardware-$MACHINE.json" 2> /dev/null

# Some VNN-COMP benchmarks are shipped as .onnx.gz / .vnnlib.gz: decompress the missing ones once (originals are kept).
find "$BENCH_DIR" -name '*.gz' -print0 | while IFS= read -r -d '' gz; do
  [ -f "${gz%.gz}" ] || gunzip -k "$gz"
done

# Everything run_instance_marabou.sh and the retry mode need, so that the commands in jobs.log are self-contained.
for var in VNN_VERIFIER CATEGORY VERSION BENCH_DIR INSTANCES_PATH OUTPUT_DIR CAMPAIGN_SCRIPTS \
           MARABOU_ROOT MARABOU_BIN MARABOU_OPTIONS TIMEOUT_SLACK CORES; do
  printf 'export %s=%q\n' "$var" "${!var}"
done > "$CAMPAIGN_SCRIPTS/campaign.env"

# III. Run the experiments in parallel.
# `parallel` spawns one `srun` per instance (one line of instances.csv: onnx, vnnlib, timeout),
# which runs run_instance_marabou.sh with the right resources.
COMMANDS_LOG="$CAMPAIGN_SCRIPTS/jobs.log"
parallel --verbose --no-run-if-empty -k --colsep ',' -j $NUM_PARALLEL_EXPERIMENTS --resume --joblog "$COMMANDS_LOG" \
  $SRUN_COMMAND bash "$CAMPAIGN_SCRIPTS/run_instance_marabou.sh" "$CAMPAIGN_SCRIPTS/campaign.env" {#} {1} {2} {3} \
  :::: "$INSTANCES_PATH"

# IV. Collect the results.
python3 "$CAMPAIGN_SCRIPTS/make_summary.py" "$OUTPUT_DIR" "$INSTANCES_PATH"
