# Jet

Attention please, Jet is landing at [lattice-land](https://github.com/lattice-land).

**Jet is a first GPU-based continuous constraint solver**. It is extended from [Turbo](https://github.com/ptal/turbo/tree/main), a GPU-based discrete constraint solver.

Currently, Jet is mainly used for [neural network verification problems](https://mattlanders.net/nn-verification.html), but it can also be applied to other general continuous constraint satisfaction problems and verification problems.

# Purpose 

Due to floating-point issues, to make a sound neural network verification tools is not an easy task. 
Therefore, we propose to use **continuous constraint programming** for **sound neural network verification**. 
In theory, ...

# Setup
 
Basically, the all implementations of Jet have been integrated in its ancestor, Turbo. So, you can directly follow the installation instructions in [HERE](https://github.com/lattice-land/.github).

In this repository, we provide the details about how to compare Jet or your neural network verification tools with  others. 
Indeed, you can use the scripts from [VNN-COMP](https://github.com/VNN-COMP). They provided a general script for running different verifiers and benchmarks. But, the limitation for this workflow is that if you want to use parallel execution to multiple instances, you will have data race issue. Therefore, we provide this new workflow to users to be able to run their experiments in parallel without issues. 

We compare Jet with selected neural network verification tools such as [alpha-beta-CROWN](https://github.com/Verified-Intelligence/alpha-beta-CROWN/tree/main), [NeuralSAT](https://github.com/dynaroars/neuralsat), [PyRAT](https://git.frama-c.com/pub/pyrat/-/tree/main), and [Marabou](https://github.com/NeuralNetworkVerification/Marabou). You can follow the installation instructions from their original repository.
Here, We only provide different scripts to execute these tools, respectively.

In addition, we also compare Jet with other constraint solvers, [IBEX](https://github.com/ibex-team/ibex-lib), [Gurobi](https://www.gurobi.com/), and [Z3](https://github.com/Z3Prover/z3).
The installation for these tools can simply use ...

```bash 
cd alpha-beta-crown/
conda activate alpha-beta-crown 
cd complete_verifier
python vnncomp_main.py [CATEGORY] [ONNX] [VNNLIB] [RESULT_FILE] [TIMEOUT] --TRY_CROWN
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
```

# Benchmarks

This is the first experimental results. We test all verifiers as following on SAT-ReLU benchmark with 5 minutes timeout for each instance. We turn-off attacks used in other neural network verification tools, since it will return a counterexample if there exists without executing constraint solving procedure.

| Verifiers | SAT | UNSAT | UNKNOWN | TIEMOUT | WRONG |
| :---      | :---| :---  |  :---   |   :---  |  :--- |
| **abcrown**   |  1 | 1    |   8     |  88     |   <span style="background-color: #ffeeee; display: block; padding: 5px;">2</span> |
| **NeuralSAT** |  50 | 50 | 0 | 0 | 0 |
| **PyRAT**     | 0 | 10 | 0 | 87 | <span style="background-color: #ffeeee; display: block; padding: 5px;">3</span> |
| **IBEX**      | 2 | 0 | 0 | 98 | 0 |
| **Z3**        | 36 | 7 | 0 | 57 | 0 |
| **Gurobi**    | 50 | 50 | 0 | 0 | 0 |
| **Jet**       | 18 | 4 | 22 | 55 | 0 |



# Related Publications

* **Talbot, P. (2026). A GPU-based Constraint Programming Solver.** [PDF](https://ptal.github.io/papers/aaai2026.pdf) 
* **Talbot, P., Pinel, F. G., & Bouvry, P. (2022, June). A Variant of Concurrent Constraint Programming on GPU. In Proceedings of the AAAI Conference on Artificial Intelligence (Vol. 36, No. 4, pp. 3830-3839).** [PDF](https://cdn.aaai.org/ojs/20298/20298-13-24311-1-2-20220628.pdf)