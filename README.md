# JET

Attention please, `JET` is landing at [lattice-land](https://github.com/lattice-land).

**JET is a first GPU-based continuous constraint solver**. It is extended from [Turbo](https://github.com/ptal/turbo/tree/main), a GPU-based discrete constraint solver.

Currently, `JET` is mainly used for [neural network verification problems](https://mattlanders.net/nn-verification.html), but it can also be applied to other general continuous constraint satisfaction problems and verification problems.

# Purpose 

Due to floating-point issues, to make a sound neural network verification tools is not an easy task. 
Therefore, we propose to use **continuous constraint programming** for **sound neural network verification**. 
In theory, continuous constraint programming solving techniques use an interval $[\ell, u]$ to overapproximate a real number $r$ such that $r \in [\ell,u]$.
This overapproximation ensures the sound representation for real numbers. Moreover, we need to use directed rounding modes to ensure the soundness during computation. Because, in computation, it will introduce floating-point errors, we have to take into them account. Otherwise, the verification result might be suffered from floating-point rounding issue. 

Indeed, using interval to overapproximate real number is not a new idea. Some existing solvers have implemented this idea already such as [IBEX](https://github.com/ibex-team/ibex-lib) and [RealPaver](https://github.com/realpaver/realpaver). However, this is the first work to propose to use this idea from **continuous constraint programming** to ensure **sound neural network verification**.


# Setup
 
The GPU solver of `JET` is developed in this repository. It started from its ancestor, `Turbo` (branch `nnv`), and the [Lattice Land](https://github.com/lattice-land) libraries:
* `solver/`: the GPU solver (`-arch jet`, and `-arch fbarebones`), built as the executable `jet_solver`;
* `third_party/`: the headers of the Lattice Land libraries it includes (cuda-battery, lala-core, lala-interval, lala-pc, lala-power, lala-parsing) and cpp-peglib.

Both are maintained here and no longer follow Turbo and the Lattice Land repositories; `VERSIONS.md` lists the commits they started from. Building needs CUDA (`nvcc` >= 12), CMake (>= 3.24), and, for `-under scip`, SCIP 10 built with exact solving (`-DSCIP_DIR=<prefix>/lib/cmake/scip`); protobuf 3.19.2 is downloaded and built when CMake configures.
```bash
cmake --workflow --preset gpu-release      # or: cmake -S . -B build/gpu-release -DGPU=ON -DCMAKE_BUILD_TYPE=Release
solver/tests/run_host_tests.sh             # the host tests of the solver (no GPU needed)
```

In this repository, we mainly provide the details about how to compare `JET` or your neural network verification tools with others. 
Of course, you can directly use the scripts from [VNN-COMP](https://github.com/VNN-COMP). They provided a general script for running different verifiers and benchmarks. 
But, the limitation for this workflow is that if you want to use parallel execution to multiple instances, you will have data race issue. Therefore, we provide this new workflow to users to be able to run their experiments in parallel without issues. 

We compare `JET` with selected neural network verification tools such as [alpha-beta-CROWN](https://github.com/Verified-Intelligence/alpha-beta-CROWN/tree/main), [NeuralSAT](https://github.com/dynaroars/neuralsat), [PyRAT](https://git.frama-c.com/pub/pyrat/-/tree/main), and [Marabou](https://github.com/NeuralNetworkVerification/Marabou). Please follow the installation instructions from their original repository.
Here, we only provide different scripts to execute these tools, respectively.

In addition, we also compare `JET` with other constraint solvers, [IBEX](https://ibex-team.github.io/ibex-lib/install-cmake.html), [Gurobi](https://www.gurobi.com/), and [Z3](https://github.com/Z3Prover/z3). These constraint solvers have linked in the cmake file of Jet. We now assume you have already installed these tools.

Let's start to fly!

# How to use?

The GPU solver of `JET` (its command-line options are in `solver/src/config.cpp`):
```bash
./build/gpu-release/solver/jet_solver -s -v -i -arch jet -vnnlib_path [vnnlib_file_path] -onnx_path [onnx_file_path]
```

Running a simple experiment for other solvers such as `IBEX`, `Z3`, `Gurobi`, you can use the following instructions.
```bash
./build/jet [solver_name] [category] [vnnlib_file_path] [onnx_file_path]
```
or 
```bash
./build/jet [solver_name] [category] [instances_file (csv)]
```
Available solver options are:
- ibex_default
- ibex_hc4
- z3
- gurobi

To run comprehensive experiments, we need to use another repository, [vnn-bench](https://github.com/ytsao/vnn_bench/tree/main). 
In vnn-bench, we provide a benchmark workflow across different verifiviers on either HPC or your local environment.
There are different scripts for running different verifiviers. 
These scripts are named by `run_[verifier]_[device].sh`

<!-- ```bash 
cd alpha-beta-crown/
conda activate alpha-beta-crown 
cd complete_verifier
python vnncomp_main.py [CATEGORY] [ONNX] [VNNLIB] [RESULT_FILE] [TIMEOUT] --NOPGD --TRY_CROWN
```

```bash
cd neuralsat
conda activate neuralsat
python main.py --net [your_network_file] --spec [your_vnnlib_file] --timeout [your_timeout] --result_file [your_result_file] --disable_attack --device [cpu/cuda]
```

```bash
cd pyrat
conda activate pyrat

python ./src/main.pyc --read "from pickle" --model_path [your_network_file] --property_path [your_vnnlib_file] --timeout [your_timeout] --config [your_config] --log_dir [your_log_dir] --log_name [your_log_name] --log_counter [your_log_counter]

python add_result.pyc "LOG_PATH/temp" [your_result_file] 
```

```bash
cd Marabou
cd ./build
./Marabou [your_network_file] [your_vnnlib_file] --timeout [your_timeout]
```

To test other constraint solvers, you can follow the following steps, no need to create an environment for these solvers to build neural network verification problems.
```bash
git clone git@github.com:ytsao/jet.git
mkdir build 
cd build 
cmake ..
make
./jet [solver_name] [your_instances_file(csv)] [category] 
``` -->

<!-- # Benchmarks

This is the first experimental results. We test all verifiers as following on SAT-ReLU benchmark with 5 minutes timeout for each instance. We turn-off attacks used in other neural network verification tools, since it will return a counterexample if there exists without executing constraint solving procedure.

| Verifiers | SAT | UNSAT | UNKNOWN | TIEMOUT | WRONG |
| :---      | :---| :---  |  :---   |   :---  |  :--- |
| **abcrown**   |  1 | 1    |   8     |  88     |   <span style="background-color: #ffeeee; display: block; padding: 5px;">2</span> |
| **NeuralSAT** |  50 | 50 | 0 | 0 | 0 |
| **PyRAT**     | 0 | 10 | 0 | 87 | <span style="background-color: #ffeeee; display: block; padding: 5px;">3</span> |
| **IBEX**      | 2 | 0 | 0 | 98 | 0 |
| **Z3**        | 36 | 7 | 0 | 57 | 0 |
| **Gurobi**    | 50 | 50 | 0 | 0 | 0 |
| **JET**       | 18 | 4 | 22 | 55 | 0 |

 -->

# Related Publications

* Tsao, Y., et al. (2026). Improving Counterexample Search in Constraint Programming for Neural Network Verification. (preprint) [PDF](https://ytsao.github.io/papers/cpaior2027.pdf)
* Tsao, Y., Talbot, P. (2026). Towards Continuous Constraint Programming for Sound Neural Network Verification. LogigNN. [PDF](https://ceur-ws.org/Vol-4276/paper1.pdf)
* Talbot, P. (2026). A GPU-based Constraint Programming Solver. [PDF](https://ptal.github.io/papers/aaai2026.pdf) 
* Talbot, P., Pinel, F. G., & Bouvry, P. (2022, June). A Variant of Concurrent Constraint Programming on GPU. In Proceedings of the AAAI Conference on Artificial Intelligence (Vol. 36, No. 4, pp. 3830-3839). [PDF](https://cdn.aaai.org/ojs/20298/20298-13-24311-1-2-20220628.pdf)
