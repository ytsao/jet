#!/bin/bash -l
#SBATCH --time=07:00:00
#SBATCH --partition=gpu
#SBATCH --nodes=2
#SBATCH --gpus-per-node=4
#SBATCH --exclusive
#SBATCH --ntasks-per-node=4 # 4 GPUs so 4 tasks per nodes.
#SBATCH --mem=0
#SBATCH -A p201230
#SBATCH --qos=default
#SBATCH --export=ALL
#SBATCH --output=slurm-fastjet-gpu-sat_relu.out

# Exits when an error occurs.
set -e
set -x # useful for debugging.

# Shortcuts of paths to benchmarking directories.
VNN_WORKFLOW_PATH=$(dirname $(realpath "run.sh"))
BENCHMARKING_DIR_PATH="$VNN_WORKFLOW_PATH/.."
BENCHMARKS_DIR_PATH="$VNN_WORKFLOW_PATH/../.."

# Configure the environment.
if [ -z "$1" ]; then
  echo "Usage: $0 <machine.sh>"
  echo "  Name of the machine running the experiments with the configuration of the environment."
  exit 1
fi
source $1
source ${BENCHMARKS_DIR_PATH}/../pybench/bin/activate

# If it has an argument, we retry the jobs that failed on a previous run.
# If the experiments were not complete, you can simply rerun the script, parallel will ignore the jobs that are already done.
if [ -n "$2" ]; then
  parallel --retry-failed --joblog $2
  exit 0
fi

# I. Define the campaign to run.
VNN_VERIFIER="sym-jet-relu-scip-abs"
CATEGORY="collins_rul_cnn_2022"
VERSION="gpu-${CATEGORY}-batch" # Note that this is only for the naming of the output directory, we do not verify the actual version of the solver.
CORES=1 # The number of cores used on the node.
MACHINE=$(basename "$1" ".sh")
INSTANCES_PATH="$BENCHMARKS_DIR_PATH/data/vnncomp2025_benchmarks/benchmarks/$CATEGORY/instances.csv"

# II. Prepare the command lines and output directory.
VNN_COMMAND="$VNN_WORKFLOW_PATH/../../../../turbo/build/gpu-release-local/turbo"
OUTPUT_DIR="$BENCHMARKS_DIR_PATH/campaign/$MACHINE/$VNN_VERIFIER-$VERSION"
mkdir -p $OUTPUT_DIR

# If we are on the HPC, we encapsulate the command in a srun command to reserve the resources needed.
if [ -n "${SLURM_JOB_NODELIST}" ]; then
  SRUN_COMMAND="srun --exclusive --cpus-per-task=$CORES --gpus-per-task=1 --nodes=1 --ntasks=1 --cpu-bind=verbose"
  NUM_PARALLEL_EXPERIMENTS=$((SLURM_JOB_NUM_NODES * 4)) # How many experiments are we running in parallel? One per GPU per default.
else
  NUM_PARALLEL_EXPERIMENTS=1
fi

DUMP_PY_PATH="$VNN_WORKFLOW_PATH/dump.py"

# For replicability.
cp -r $VNN_WORKFLOW_PATH $OUTPUT_DIR/
cp $INSTANCES_PATH $OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")/

# Store the description of the hardware on which this campaign is run.
lshw -json > $OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")/hardware-"$MACHINE".json 2> /dev/null

# III. Run the experiments in parallel.
# The `parallel` command spawns one `srun` command per experiment, which executes the orca verifier with the right resources.
COMMANDS_LOG="$OUTPUT_DIR/$(basename "$VNN_WORKFLOW_PATH")/jobs.log"
parallel --verbose --no-run-if-empty --rpl '{} uq()' -k --colsep ',' -j $NUM_PARALLEL_EXPERIMENTS --resume --joblog $COMMANDS_LOG $SRUN_COMMAND $VNN_COMMAND -s -v -i -timeout_s {3} -arch jet -jet_affine v2 -jet_symbolic -jet_backward spec -jet_linear auto -jet_bwd_clip -split_on relu -relu_order abs -relu_score smear -relu_leaf input -jet_var_select abs -abs_beta 0.5 -abs_psi std -abs_grad interval -abs_dive_count on -jet_candidates -jet_cand_every 1 -jet_cand_grad on -under scip -scip_mode race -scip_cex exact -scip_max_unstable 20 -scip_time_ratio 0.02 -scip_time_min 0.5 -scip_time_max 30 -scip_threads 30 -value_order indomain_split -disable_simplify -vnnlib_path ${BENCHMARKS_DIR_PATH}/data/vnncomp2025_benchmarks/benchmarks/${CATEGORY}/{2} -onnx_path ${BENCHMARKS_DIR_PATH}/data/vnncomp2025_benchmarks/benchmarks/${CATEGORY}/{1} '2>&1' '|' python3 $DUMP_PY_PATH $OUTPUT_DIR $VNN_VERIFIER {1} {2} {3} :::: $INSTANCES_PATH
