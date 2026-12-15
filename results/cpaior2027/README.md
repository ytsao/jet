# CPAIOR 2027 results

Raw results of the experiments in *Improving Counterexample Search in Constraint Programming for Neural Network
Verification* (CPAIOR 2027), and the scripts that turn them into the tables and figures of the paper.
The scripts only read the data; they never modify a result file.

## Layout

One folder per benchmark: `sat_relu`, `cersyve`, `acasxu_2023`, `safenlp_2024`, `tllverifybench_2023`.

| Solver | Files in `<bench>/` |
|---|---|
| JET (12 configurations) | `sym-jet-*-<bench>-batch.csv` (midpoint), `sym-jet-scip-*-<bench>-v2.csv` (MsUA), with one folder of per-instance logs each |
| αβ-CROWN, PyRAT, Marabou | `abcrown-cuda-<bench>/`, `pyrat-vnncomp-<bench>/`, `marabou-default-<bench>/` (each with `summary.csv`) |
| Ibex, SCIP, Z3 | `ibex-default-cpu-<bench>.csv`, `scip-cpu-<bench>.csv`, `z3-cpu-<bench>.csv`, with a folder of per-instance logs each |

JET configuration names (paper, Table 5) and their CSV files:

| Paper name | CSV file |
|---|---|
| JET-Mid-Input-Largest | `sym-jet-gpu-<bench>-batch.csv` |
| JET-Mid-Input-ABT | `sym-jet-abs-gpu-<bench>-batch.csv` |
| JET-Mid-ReLU-Largest | `sym-jet-relu-gpu-<bench>-batch.csv` |
| JET-Mid-ReLU-ABT | `sym-jet-relu-abs-gpu-<bench>-batch.csv` |
| JET-MsUA-Input-Largest-{node,leaf} | `sym-jet-scip-input[-leaf]-gpu-<bench>-v2.csv` |
| JET-MsUA-Input-ABT-{node,leaf} | `sym-jet-scip-abs-input[-leaf]-gpu-<bench>-v2.csv` |
| JET-MsUA-ReLU-Largest-{node,leaf} | `sym-jet-scip-relu[-leaf]-gpu-<bench>-v2.csv` |
| JET-MsUA-ReLU-ABT-{node,leaf} | `sym-jet-scip-abs-relu[-leaf]-gpu-<bench>-v2.csv` |

## Tables of the paper: `tables.py`

Requires Python 3.8+ and the standard library only (it imports `analyze_scip.py` from this folder).

```bash
cd results/cpaior2027
python3 tables.py --text              # read the numbers in the terminal
python3 tables.py --out tables.tex    # LaTeX of Tables 1, 2, 3, 4 and 7
python3 tables.py --check             # compare every number with the submitted paper
```

| Option | Effect |
|---|---|
| (none) | LaTeX on stdout |
| `--out FILE` | write the LaTeX into `FILE` |
| `--text` | plain text instead of LaTeX |
| `--tables 1,4` | only some tables (default `1,2,3,4,7`) |
| `--check` | print the numbers that differ from the paper; exit code 1 if any |
| `--verbose` | also print notes on the data on stderr (late answers, instances not run, ...) |

The tables:

| Table | Content |
|---|---|
| 1 | MsUA versus the midpoint strategy: unsat, sat and average time per configuration |
| 2 | SCIP analysis of the MsUA configurations: found% and pruned% |
| 3 | worst / mean / best solved instances over the six configurations of each variable selection |
| 4 | solved, ratio and time of every solver and of JET-MsUA-Input-{Largest,ABT}-node |
| 7 | (appendix) unsat, sat and time of every solver and of the 12 JET configurations |

### Using the LaTeX

`tables.tex` starts with the color definitions and the macros used for the highlighting (`\best`, `\second`,
`\more`, `\less`, `\same`); keep them once in the preamble of the paper. The packages needed are
`xcolor` (with the `table` option), `booktabs`, `multirow` and `graphicx`. Each table is a complete
`table` environment with its caption and a label `tab:t<number>`.

Highlighting:

* Table 1: an MsUA cell is green and bold if it solves more instances than the midpoint row of the same block,
  yellow and bold if fewer, grey if as many.
* Table 3: bold for the strictly better variable selection.
* Tables 4 and 7: green for the best and yellow for the second-best number of solved instances per benchmark
  (Table 7: per unsat column and per sat column).

### Definitions

* **time**: average runtime (s) over the solved instances; `-` when none is solved.
  JET: `time` of its CSV. αβ-CROWN, PyRAT, Marabou: the time of the verifier only (`verifier_time_s`,
  `pyrat_time_s`, `marabou_time_s`), without start-up and preparation. Ibex: `cpu_time`. SCIP and Z3: read in
  the log of each instance (`Solving Time (sec)`, `runtiem`).
* **ratio**: solved instances / instances of the benchmark.
* **found%** = 100 · Σ `scip_nodes_found` / Σ `scip_nodes_solved`;
  **pruned%** = 100 · Σ (`race_subtrees_pruned` + `race_subtrees_closed_after`) / Σ `scip_nodes_solved`;
  `–` when no SCIP call completed, `<0.01` when positive but below 0.005.
* **Total** (Table 7): sat = instances where at least one solver found a counterexample; unsat = the other
  instances of the benchmark.

### Conventions on the data

* The instances of a benchmark are those of the JET campaigns. The instance list of the baselines on
  `sat_relu` repeats `sat_v6_c27` and `unsat_v6_c30`; they count once (98 instances).
* An answer given after the timeout counts as solved, with its time capped at the timeout, as in the paper.
  This only happens for Ibex on `sat_relu` (3 instances, 100.6–107.4 s of CPU time).
* An instance that was not run counts as not solved. This only happens for Ibex on `tllverifybench_2023`
  (12 of the 32 instances were run).
* A crash (`error`, e.g. the segfaults of Ibex) or an `unknown` counts as not solved.

`--verbose` lists these cases.

## Other scripts

| Script | Use |
|---|---|
| `analyze_scip.py` | per-configuration summary of the JET campaigns (status, who found the counterexample, SCIP statistics); `python3 analyze_scip.py <bench>/` |
| `plot.py` | figures of found% and pruned% per benchmark; `python3 plot.py <bench>/ --out figures` (needs matplotlib) |
| `msua.py` | runtime ratios between configurations, from times typed into the script |
