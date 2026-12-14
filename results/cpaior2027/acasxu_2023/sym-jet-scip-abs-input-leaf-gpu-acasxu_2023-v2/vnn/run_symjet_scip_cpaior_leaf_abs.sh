#!/bin/bash -l
#SBATCH --time=06:00:00
#SBATCH --partition=gpu
#SBATCH --nodes=2
#SBATCH --gpus-per-node=4
#SBATCH --exclusive
#SBATCH --ntasks-per-node=4 # 4 GPUs so 4 tasks per nodes.
#SBATCH --mem=0
#SBATCH -A p201230
#SBATCH --qos=default
#SBATCH --export=ALL
#SBATCH --output=slurm-symjet-scip-%j.out

# JET-ABT with the under-approximation of the paper (candidates at every node, then SCIP in exact mode, race).
#
# Usage (submit from the directory of `run.sh`, as the other campaign scripts):
#   sbatch run_symjet_scip.sh <machine.sh> <category> [input|relu|auto]   run (or resume) a campaign
#   sbatch run_symjet_scip.sh <machine.sh> <category> <mode> <jobs.log>   retry the failed jobs of a campaign
#   DRY_RUN=1 bash run_symjet_scip.sh <machine.sh> <category> [mode]      print the commands without running them
# <category>: a directory of vnncomp2025_benchmarks/benchmarks (e.g. acasxu_2023, cora_2024, metaroom_2023).
# <mode>: input = Table 1 (input splitting), relu = Table 2 (ReLU splitting), auto (default) = from the category.

# Exits when an error occurs.
set -e
set -x # useful for debugging.

# Shortcuts of paths to benchmarking directories.
# Note: `realpath "run.sh"` is relative to the directory where sbatch is called (submit from the `vnn` directory).
VNN_WORKFLOW_PATH=$(dirname $(realpath "run.sh"))
BENCHMARKING_DIR_PATH="$VNN_WORKFLOW_PATH/.."
BENCHMARKS_DIR_PATH="$VNN_WORKFLOW_PATH/../.."

# Configure the environment.
if [ -z "$1" ] || [ -z "$2" ]; then
  echo "Usage: $0 <machine.sh> <category> [input|relu|auto] [jobs.log to retry]"
  exit 1
fi
source $1
source ${BENCHMARKS_DIR_PATH}/../pybench/bin/activate

# If a job log is given, we retry the jobs that failed on a previous run.
# If the experiments were not complete, you can simply rerun the script, parallel will ignore the jobs that are already done.
if [ -n "$4" ]; then
  parallel --retry-failed --joblog $4
  exit 0
fi

# I. Define the campaign to run.
CATEGORY="$2"
MODE="${3:-auto}"
if [ "$MODE" = "auto" ]; then
  case "$CATEGORY" in
    sat_relu*|cersyve*|acasxu*|safenlp*|tllverifybench*) MODE="input" ;;  # Table 1: inputs <= 100
    *) MODE="relu" ;;                                                        # Table 2: inputs > 100
  esac
fi
VNN_VERIFIER="sym-jet-scip-abs-$MODE-leaf"
VERSION="gpu-${CATEGORY}-v2" # Only for the naming of the output directory (v2: the resources of SCIP fixed).
MACHINE=$(basename "$1" ".sh")
INSTANCES_PATH="$BENCHMARKS_DIR_PATH/data/vnncomp2025_benchmarks/benchmarks/$CATEGORY/instances.csv"
if [ ! -f "$INSTANCES_PATH" ]; then
  echo "No instances: $INSTANCES_PATH"
  exit 1
fi

# Resources of one experiment (one GPU): a quarter of the CPU cores and of the memory of a node.
# The SCIP workers are processes, each needs its own core: -scip_threads = cores - 2 (the other two for the
# main thread of turbo and the dispatcher of SCIP). Set CORES_PER_NODE to the number of physical cores if
# hyperthreading is on.
TASKS_PER_NODE=4
CORES_PER_NODE=${CORES_PER_NODE:-${SLURM_CPUS_ON_NODE:-$(nproc)}}
CORES=$(( CORES_PER_NODE / TASKS_PER_NODE ))
SCIP_THREADS=$(( CORES > 3 ? CORES - 2 : 1 ))
MEM_PER_TASK_MB=$(( $(free -m | awk '/^Mem:/ {print $2}') * 9 / 10 / TASKS_PER_NODE ))
# Every SCIP worker holds a copy of the network, and the MIP of a node has one variable per neuron: on the
# convolutional networks (millions of sparse weights), fewer workers keep the memory of a task bounded.
case "$CATEGORY" in
  cora*|metaroom*|soundnessbench*|malbeware*|collins*|relusplitter*) SCIP_THREADS=$(( SCIP_THREADS < 4 ? SCIP_THREADS : 4 )) ;;
esac

# II. The options of JET (the paper: propagation, ABT, under-approximation).
# Propagation: forward symbolic bounds for small networks, CROWN back-substitution otherwise; with ReLU
# splitting (large networks), the backward contractor from 64 inputs, so that the symbolic forms fit in memory.
PROP="-arch jet -jet_affine v2 -jet_symbolic -jet_backward spec -jet_linear auto -jet_bwd_clip -value_order indomain_split -disable_simplify"
ABT="-jet_var_select abs -abs_beta 0.5 -abs_psi std -abs_grad interval -abs_dive_count on"
UNDER="-jet_candidates -jet_cand_every 1 -jet_cand_grad on -under scip -scip_mode race -scip_at leaf -scip_cex exact -scip_max_unstable 2147483647 -scip_time_ratio 0.02 -scip_time_min 0.5 -scip_time_max 30 -scip_threads $SCIP_THREADS"
if [ "$MODE" = "input" ]; then
  SPLIT="-split_on input"
else
  SPLIT="-split_on relu -relu_order abs -relu_score smear -relu_leaf input"
fi
JET_OPTIONS="$PROP $SPLIT $ABT $UNDER"

# III. Prepare the command lines and output directory.
VNN_COMMAND="$VNN_WORKFLOW_PATH/../../../../turbo/build/gpu-release-local/turbo"
OUTPUT_DIR="$BENCHMARKS_DIR_PATH/campaign/$MACHINE/$VNN_VERIFIER-$VERSION"
WORKFLOW_COPY="$OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")"
mkdir -p $OUTPUT_DIR

# If we are on the HPC, we encapsulate the command in a srun command to reserve the resources needed.
# --mem: without it, a step may take all the memory of the job on its node (--mem=0), and the other steps of
# the node wait ("step creation temporarily disabled ... Requested nodes are busy").
if [ -n "${SLURM_JOB_NODELIST}" ]; then
  SRUN_COMMAND="srun --exclusive --cpus-per-task=$CORES --mem=${MEM_PER_TASK_MB}M --gpus-per-task=1 --nodes=1 --ntasks=1 --cpu-bind=verbose"
  NUM_PARALLEL_EXPERIMENTS=$((SLURM_JOB_NUM_NODES * TASKS_PER_NODE)) # One experiment per GPU.
else
  SRUN_COMMAND=""
  NUM_PARALLEL_EXPERIMENTS=1
fi

DUMP_PY_PATH="$VNN_WORKFLOW_PATH/dump.py"

# For replicability.
cp -r $VNN_WORKFLOW_PATH $OUTPUT_DIR/
cp $INSTANCES_PATH $WORKFLOW_COPY/
cp "$0" $WORKFLOW_COPY/ 2> /dev/null || true
cat > $WORKFLOW_COPY/resources.txt <<EOF
category=$CATEGORY mode=$MODE
CORES_PER_NODE=$CORES_PER_NODE CORES=$CORES SCIP_THREADS=$SCIP_THREADS MEM_PER_TASK_MB=$MEM_PER_TASK_MB
JET_OPTIONS=$JET_OPTIONS
EOF

# Store the description of the hardware on which this campaign is run.
lshw -json > $WORKFLOW_COPY/hardware-"$MACHINE".json 2> /dev/null || true

# IV. Run the experiments in parallel.
# The `parallel` command spawns one `srun` command per experiment, which executes the verifier with the right resources.
#  * `set -o pipefail;`: the exit value in the job log is that of turbo when it fails (a crash), not only that of dump.py.
#  * `timeout -s KILL <timeout + 60 s>`: a hard limit on the experiment, as the timeout of turbo is only checked
#    between the nodes of the search (the SCIP workers end when turbo does: their socket closes).
COMMANDS_LOG="$WORKFLOW_COPY/jobs.log"
PARALLEL_FLAGS="--verbose --no-run-if-empty --rpl '{} uq()' -k --colsep , -j $NUM_PARALLEL_EXPERIMENTS --resume --joblog $COMMANDS_LOG"
if [ -n "$DRY_RUN" ]; then PARALLEL_FLAGS="$PARALLEL_FLAGS --dry-run"; fi
eval parallel $PARALLEL_FLAGS \
  "'set -o pipefail;'" $SRUN_COMMAND timeout -s KILL "'{=3 \$_=int(\$_)+60 =}'" \
  $VNN_COMMAND -s -v -i -timeout_s {3} $JET_OPTIONS \
  -vnnlib_path ${BENCHMARKS_DIR_PATH}/data/vnncomp2025_benchmarks/benchmarks/${CATEGORY}/{2} \
  -onnx_path ${BENCHMARKS_DIR_PATH}/data/vnncomp2025_benchmarks/benchmarks/${CATEGORY}/{1} \
  "'2>&1'" "'|'" python3 $DUMP_PY_PATH $OUTPUT_DIR $VNN_VERIFIER {1} {2} {3} :::: $INSTANCES_PATH
