#!/bin/bash -l
#SBATCH --time=08:40:00
#SBATCH --partition=gpu
#SBATCH --nodes=1
#SBATCH --gres=gpu:1
#SBATCH --exclusive
#SBATCH --ntasks-per-node=1 # 4 GPUs so 4 tasks per nodes.
#SBATCH --mem=0
#SBATCH --qos=normal
#SBATCH --export=ALL
#SBATCH --output=slurm-neuralsat-gpu.out

# Exits when an error occurs.
set -e
set -x # useful for debugging.


source ${HOME}/tools/miniconda3/etc/profile.d/conda.sh
conda activate neuralsat
module load math/Gurobi

./run_all_categories.sh v1 ${HOME}/code/neuralsat/vnncomp_scripts $(pwd) results_sat_relu_neuralsat_gpu.csv counterexamples_sat_relu_neuralsat_gpu "sat_relu" all
