# Jet

Attention, Jet is landing at lattice-land.

Jet is a GPU-based continuous constraint solver. It is extended from Turbo, a GPU-based discrete constraint solver.

Currently, Jet is mainly used for neural network verification problems, but it can also be applied to other continuous constraint satisfaction problems.

# Setup





# Benchmarks

We compare Jet with selected neural network verification tools such as alpha-beta-CROWN, NeuralSAT, PyRAT, and Marabou. You can follow the installation instructions from their original repository.
We also provide a bash file to execute these tools smoothly.

```bash 
cd alpha-beta-crown/
conda activate alpha-beta-crown 
cd complete_verifier
python abcrown --config [your_config_file]
```

```bash
cd neuralsat
conda activate neuralsat
python main.py --net [your_network_file] --spec [your_vnnlib_file] --disable_attack --device [cpu/cuda]
```

```bash
cd pyrat
conda activate pyrat
python ./src/main.pyc 
```

```bash
cd Marabou
cd ./build
./Marabou [your_network_file] [your_vnnlib_file] --timeout 300
```