#!/bin/bash -l
#SBATCH --time=08:40:00
#SBATCH --partition=batch
#SBATCH --nodes=1
#SBATCH --exclusive
#SBATCH --ntasks-per-node=1 # 4 GPUs so 4 tasks per nodes.
#SBATCH --mem=0
#SBATCH --qos=normal
#SBATCH --export=ALL
#SBATCH --output=slurm-alpha-beta-crown-cpu.out

set -e
set -x

# 1. 先載入系統模組 (提供 GLIBCXX_3.4.29 所需的基礎環境)
module load lang/Python/3.11.5-GCCcore-13.2.0

# 2. 初始化並激活 Conda
source ${HOME}/tools/miniconda3/etc/profile.d/conda.sh
conda activate alpha-beta-crown

# 3. 【關鍵修復】確保 Conda 環境路徑與其庫路徑優先
# 這能解決 GLIBCXX 錯誤，並確保 python 指向 conda 而非 module 帶來的 python
export PATH="${CONDA_PREFIX}/bin:$PATH"
export LD_LIBRARY_PATH="${CONDA_PREFIX}/lib:$LD_LIBRARY_PATH"

# 4. 強制隔離環境，忽略 ~/.local 底下的衝突套件
export PYTHONNOUSERSITE=1
unset PYTHONPATH

# 5. 設定 VNNCOMP 要求的路徑
export VNNCOMP_PYTHON_PATH="${CONDA_PREFIX}/bin"

# 6. 驗證環境 (若報錯則會立即停止，不會浪費 30 分鐘)
which python
python -c "import sklearn; import torch; print('環境檢查成功！')"

# 執行任務
./run_all_categories.sh v1 ${HOME}/code/alpha-beta-CROWN/vnncomp_scripts $(pwd) results_sat_relu_alpha_beta_crown_cpu.csv counterexamples_sat_relu_alpha_beta_crown_cpu "sat_relu" all
