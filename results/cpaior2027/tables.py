#!/usr/bin/env python3
"""The result tables of the CPAIOR 2027 paper, computed from the campaigns in this folder (read-only).

  Table 1  MsUA versus the midpoint strategy (unsat, sat, time).
  Table 2  SCIP analysis: found% and pruned% of the SCIP calls that completed.
  Table 3  Solved instances (worst, mean, best) over the six configurations of each variable selection.
  Table 4  VNN-COMP 2025: solved, ratio, time of every solver and of JET-MsUA-Input-<Largest/ABT>-node.
  Table 7  Appendix: unsat, sat, time of every solver and of the twelve JET configurations.

Usage:
  python3 tables.py                      LaTeX of the five tables on stdout
  python3 tables.py --out tables.tex     ... into a file
  python3 tables.py --text               plain text (to read the numbers in a terminal)
  python3 tables.py --check              compare every number with the submitted version of the paper
  python3 tables.py --verbose ...        also print the notes on the data (stderr)

Data (one folder per benchmark, e.g. sat_relu/):
  * JET: the CSV of each configuration (`status`, `time`, and the log of turbo with the `%%%nnv-stat` lines),
    read with analyze_scip.load_config;
  * αβ-CROWN, PyRAT, Marabou: <solver>-<benchmark>/summary.csv (`result`, and the time of the verifier only:
    `verifier_time_s`, `pyrat_time_s`, `marabou_time_s`, i.e. without the start-up and the preparation);
  * Ibex, SCIP, Z3: <ibex-default|scip|z3>-cpu-<benchmark>.csv (`status`); the time of Ibex is its `cpu_time`
    column, that of SCIP and Z3 is read in the log of the instance, <solver>-cpu-<benchmark>/<configuration>.json
    (`Solving Time (sec)` of SCIP, `runtiem` of Z3; the last run when a log holds two). An answer given after the
    timeout counts with its time capped at the timeout, as in the paper (Ibex, sat_relu: 3 instances); an
    instance that was not run counts as not solved (Ibex, tllverifybench: 20 of the 32 instances).
The instances of a benchmark are those of the JET campaigns; a baseline instance outside them is left out
(sat_relu: the instance list of the baselines repeats two instances, sat_v6_c27 and unsat_v6_c30; they
count once, as in the JET campaigns: 98 instances).

Definitions (as in the paper):
  time      average runtime (s) over the solved instances; "-" when none is solved.
  found%    100 * sum scip_nodes_found / sum scip_nodes_solved
  pruned%   100 * sum (race_subtrees_pruned + race_subtrees_closed_after) / sum scip_nodes_solved
            "–" when no SCIP call completed, "<0.01" when positive but below 0.005.
  Total     (Table 7) sat = instances for which at least one solver found a counterexample; unsat = the other
            instances of the benchmark (as in the paper; --verbose says how many of them a solver proved).

Highlighting (macros defined in PREAMBLE, to paste once into the paper):
  Table 1  \\more{} (bold, green) more instances than the midpoint row of the same block, \\less{} (bold, yellow)
           fewer, \\same{} (grey) as many; the midpoint rows and the times are not highlighted.
  Table 3  bold: the strictly better variable selection.
  Table 4  \\best{} / \\second{}: best and second-best numbers of solved instances per benchmark.
  Table 7  \\best{} / \\second{}: best and second-best per unsat column and per sat column.
Only the standard library is needed.
"""
import argparse
import csv
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from analyze_scip import load_config, to_int  # noqa: E402

csv.field_size_limit(sys.maxsize)

VERBOSE = False  # --verbose: print the notes on the data (late answers, instances not run, ...)


def note(*args, **kwargs):
    if VERBOSE:
        print(*args, **kwargs)

BENCHES = [('sat_relu', 'sat-relu'), ('cersyve', 'cersyve'), ('acasxu_2023', 'acasxu'),
           ('safenlp_2024', 'safenlp'), ('tllverifybench_2023', 'tllverifybench')]

# name in the paper -> CSV file ({b} = benchmark folder)
JET = {
    'JET-Mid-Input-Largest': 'sym-jet-gpu-{b}-batch.csv',
    'JET-MsUA-Input-Largest-leaf': 'sym-jet-scip-input-leaf-gpu-{b}-v2.csv',
    'JET-MsUA-Input-Largest-node': 'sym-jet-scip-input-gpu-{b}-v2.csv',
    'JET-Mid-ReLU-Largest': 'sym-jet-relu-gpu-{b}-batch.csv',
    'JET-MsUA-ReLU-Largest-leaf': 'sym-jet-scip-relu-leaf-gpu-{b}-v2.csv',
    'JET-MsUA-ReLU-Largest-node': 'sym-jet-scip-relu-gpu-{b}-v2.csv',
    'JET-Mid-Input-ABT': 'sym-jet-abs-gpu-{b}-batch.csv',
    'JET-MsUA-Input-ABT-leaf': 'sym-jet-scip-abs-input-leaf-gpu-{b}-v2.csv',
    'JET-MsUA-Input-ABT-node': 'sym-jet-scip-abs-input-gpu-{b}-v2.csv',
    'JET-Mid-ReLU-ABT': 'sym-jet-relu-abs-gpu-{b}-batch.csv',
    'JET-MsUA-ReLU-ABT-leaf': 'sym-jet-scip-abs-relu-leaf-gpu-{b}-v2.csv',
    'JET-MsUA-ReLU-ABT-node': 'sym-jet-scip-abs-relu-gpu-{b}-v2.csv',
}
SELECTIONS = ['Largest', 'ABT']
SPLITS = ['Input', 'ReLU']
UNDERS = [('Mid', 'Midpoint'), ('MsUA-leaf', 'MsUA-leaf'), ('MsUA-node', 'MsUA-node')]


def jet_name(split, sel, under):
    if under == 'Mid':
        return f'JET-Mid-{split}-{sel}'
    return f'JET-MsUA-{split}-{sel}-{under.split("-")[1]}'


# solver -> (folder glob prefix, time column)
# solver -> (prefix of <prefix>-cpu-<bench>.csv, how the time of an instance is read)
GENERIC = [('Ibex', 'ibex-default', 'cpu_time'), ('SCIP', 'scip', 'log'), ('Z3', 'z3', 'log')]
# the time in the log of an instance (<prefix>-cpu-<bench>/<configuration>.json), the last one if it holds two runs
LOG_TIME = {'scip': r'Solving Time \(sec\)\s*:\s*([\d.]+)', 'z3': r'runti(?:e|me)m?:\s*([\d.]+)',
            'ibex-default': r'cpu time used:\s*([\d.]+)s'}
NNV = [('αβ-CROWN', 'abcrown-cuda', 'verifier_time_s'), ('PyRAT', 'pyrat-vnncomp', 'pyrat_time_s'),
       ('Marabou', 'marabou-default', 'marabou_time_s')]
TEX_NAME = {'αβ-CROWN': r'$\alpha\beta$-CROWN'}

PREAMBLE = r"""% Needs \usepackage[table]{xcolor}, booktabs, multirow (and graphicx for \rotatebox in Table 1).
\definecolor{bestgreen}{RGB}{226,239,218}
\definecolor{secondyellow}{RGB}{255,242,204}
\definecolor{samegrey}{RGB}{235,235,235}
\providecommand{\best}[1]{\cellcolor{bestgreen}\textbf{#1}}
\providecommand{\second}[1]{\cellcolor{secondyellow}\textbf{#1}}
\providecommand{\more}[1]{\cellcolor{bestgreen}\textbf{#1}}
\providecommand{\less}[1]{\cellcolor{secondyellow}\textbf{#1}}
\providecommand{\same}[1]{\cellcolor{samegrey}#1}
"""


# --------------------------------------------------------------------------------------------- loading

def norm(path):
    """`onnx/medical/x.onnx` (baselines) and `onnx_medical_x.onnx` (JET) name the same file."""
    return path.replace('/', '_')


class Result:
    """The answers of one solver on one benchmark: instance -> ('sat' | 'unsat' | other, time)."""

    def __init__(self, answers=None, fixed=None, source=''):
        self.answers = answers or {}
        self.fixed = fixed  # (unsat, sat, time) when there is no per-instance data
        self.source = source

    def count(self, ans):
        if self.fixed is not None:
            return self.fixed[0 if ans == 'unsat' else 1]
        return sum(1 for a, _ in self.answers.values() if a == ans)

    @property
    def unsat(self):
        return self.count('unsat')

    @property
    def sat(self):
        return self.count('sat')

    @property
    def solved(self):
        return self.unsat + self.sat

    @property
    def time(self):
        if self.fixed is not None:
            return self.fixed[2]
        ts = [t for a, t in self.answers.values() if a in ('sat', 'unsat') and t is not None]
        return sum(ts) / len(ts) if ts else None


def load_jet(bench, name):
    path = os.path.join(HERE, bench, JET[name].format(b=bench))
    _, inst = load_config(path)
    if inst is None:
        sys.exit(f'error: no data in {path}')
    status = {'SATISFIED': 'sat', 'UNSATISFIABLE': 'unsat'}
    answers = {key: (status.get(r['status'], r['status'].lower()), r['time']) for key, r in inst.items()}
    return Result(answers, source=os.path.relpath(path, HERE)), inst


def to_float_or_none(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def load_summary(bench, prefix, time_col, instances):
    paths = sorted(glob.glob(os.path.join(HERE, bench, f'{prefix}*-{bench}', 'summary.csv')))
    if not paths:
        return None
    path = paths[0]
    with open(path, newline='') as f:
        rows = list(csv.DictReader(f))
    if time_col is None:  # generic solvers: the first time column present
        time_col = next((c for c in ('solver_time_s', 'time_s', 'wall_time_s') if c in rows[0]), None)
    answers, dropped = {}, []
    for r in rows:
        key = (norm(r['onnx']), norm(r['vnnlib']))
        if key not in instances:
            dropped.append(key)
            continue
        answers[key] = ((r['result'] or '').strip().lower(), to_float_or_none(r.get(time_col)))
    missing = len(instances) - len(answers)
    if dropped or missing:
        note(f'note: {os.path.relpath(path, HERE)}: {len(dropped)} instances outside the JET campaigns left out'
              + (f', {missing} JET instances absent' if missing else ''), file=sys.stderr)
    return Result(answers, source=os.path.relpath(path, HERE))


def load_cpu_solver(bench, prefix, time_how, instances):
    """Ibex, SCIP, Z3: <bench>/<prefix>-cpu-<bench>.csv (`status`), the time from its `cpu_time` column or from
    the log of the instance. As in the paper, an answer given after the timeout counts, with its time capped at
    the timeout (Ibex reports `sat` when it has a solution box at its time limit); the script lists them."""
    path = os.path.join(HERE, bench, f'{prefix}-cpu-{bench}.csv')
    if not os.path.exists(path):
        return None
    with open(path, newline='') as f:
        rows = list(csv.DictReader(f))
    answers, late, no_time = {}, [], []
    for r in rows:
        key = (r['network_filename'], r['vnnlib_filename'])
        if key not in instances:
            continue
        status = (r['status'] or '').strip().lower()
        t = None
        if status in ('sat', 'unsat'):
            if time_how == 'log':
                log = os.path.join(HERE, bench, f'{prefix}-cpu-{bench}', r['configuration'] + '.json')
                try:
                    with open(log, errors='replace') as f:
                        found = re.findall(LOG_TIME[prefix], f.read())
                    t = float(found[-1]) if found else None
                except OSError:
                    t = None
            else:
                t = to_float_or_none(r.get(time_how))
            if t is None:
                no_time.append(key)
            elif t > float(r['timeout']):
                late.append((key[0], status, t))
                t = float(r['timeout'])
        answers[key] = (status, t)
    rel = os.path.relpath(path, HERE)
    if late:
        note(f'note: {rel}: {len(late)} answers after the timeout, counted with the time capped: {late}', file=sys.stderr)
    if no_time:
        note(f'warning: {rel}: no time for {len(no_time)} solved instances: {no_time[:3]}', file=sys.stderr)
    if len(answers) < len(instances):
        note(f'warning: {rel}: {len(instances) - len(answers)} of the {len(instances)} instances were not run '
              '(counted as not solved)', file=sys.stderr)
    return Result(answers, source=rel)


def load_all():
    data = {}  # bench -> {'jet': {name: Result}, 'stats': {name: inst}, 'solvers': {name: Result}, 'n': int}
    for bench, _ in BENCHES:
        d = {'jet': {}, 'stats': {}, 'solvers': {}}
        for name in JET:
            d['jet'][name], d['stats'][name] = load_jet(bench, name)
        instances = set(d['jet']['JET-Mid-Input-Largest'].answers)
        for name in JET:
            if set(d['jet'][name].answers) != instances:
                note(f'warning: {bench}/{name} does not have the same instances as JET-Mid-Input-Largest',
                      file=sys.stderr)
        d['n'] = len(instances)
        for solver, prefix, col in GENERIC + NNV:
            if (solver, prefix, col) in GENERIC:
                r = load_cpu_solver(bench, prefix, col, instances)
            else:
                r = load_summary(bench, prefix, col, instances)
            if r is None:
                note(f'warning: no data for {solver} on {bench}', file=sys.stderr)
                r = Result(fixed=(0, 0, None), source='none')
            d['solvers'][solver] = r
        data[bench] = d
    return data


# --------------------------------------------------------------------------------------------- numbers

def half_up(x, digits):
    """81.25 -> 81.3 (as in the paper), not 81.2 as '%.1f' does."""
    from decimal import Decimal, ROUND_HALF_UP
    return str(Decimal(repr(x)).quantize(Decimal(1).scaleb(-digits), rounding=ROUND_HALF_UP))


def fmt_time(t):
    return '-' if t is None else f'{t:.2f}'


def fmt_pct(x):
    if x is None:
        return '–'
    if x == 0:
        return '0'
    if x < 0.005:
        return '<0.01'
    return f'{x:.2f}'


def scip_pct(inst):
    """(found%, pruned%) over the SCIP calls that completed, or (None, None) if none completed."""
    s = lambda k: sum(to_int(r['stats'].get(k)) for r in inst.values())
    calls = s('scip_nodes_solved')
    if calls == 0:
        return None, None
    pruned = s('race_subtrees_pruned') + s('race_subtrees_closed_after')
    return 100.0 * s('scip_nodes_found') / calls, 100.0 * pruned / calls


def total(d):
    """The Total row of Table 7, as in the paper: sat = instances for which a solver found a counterexample,
    unsat = the other instances of the benchmark. Also returns how many of the unsat ones a solver proved, and
    the instances on which two solvers disagree."""
    sat, proved, conflicts = set(), set(), set()
    results = list(d['jet'].values()) + [r for r in d['solvers'].values() if r.fixed is None]
    for r in results:
        for key, (a, _) in r.answers.items():
            (sat if a == 'sat' else proved if a == 'unsat' else set()).add(key)
    conflicts = sorted(sat & proved)
    return d['n'] - len(sat), len(sat), len(proved - sat), conflicts


def d_n(data, b):
    return data[b]['n']


def ranks(values):
    """value -> 1 (best) or 2 (second best), on the distinct values > 0."""
    distinct = sorted({v for v in values if v > 0}, reverse=True)
    return {v: i + 1 for i, v in enumerate(distinct[:2])}


def hl(v, rank, text=None):
    text = str(v) if text is None else text
    return {1: r'\best{%s}', 2: r'\second{%s}'}.get(rank.get(v), '%s') % text


def bench_header(n_cols, sub, first=''):
    names = ' & '.join(r'\multicolumn{%d}{c}{\textbf{%s}}' % (n_cols, p) for _, p in BENCHES)
    rules = ' '.join(r'\cmidrule(lr){%d-%d}' % (2 + i * n_cols + first, 1 + (i + 1) * n_cols + first)
                     for i in range(len(BENCHES)))
    subs = ' & '.join([' & '.join(r'\textsc{%s}' % s for s in sub)] * len(BENCHES))
    return names, rules, subs


# --------------------------------------------------------------------------------------------- tables

def table1(data, text=False):
    rows = []
    for sel in SELECTIONS:
        for split in SPLITS:
            mid = {b: data[b]['jet'][jet_name(split, sel, 'Mid')] for b, _ in BENCHES}
            for under, label in UNDERS:
                cells = []
                for b, _ in BENCHES:
                    r = data[b]['jet'][jet_name(split, sel, under)]
                    for v, ref in ((r.unsat, mid[b].unsat), (r.sat, mid[b].sat)):
                        if under == 'Mid' or text:
                            cells.append(str(v))
                        else:
                            cells.append((r'\more{%d}' if v > ref else r'\less{%d}' if v < ref else r'\same{%d}') % v)
                    cells.append(fmt_time(r.time))
                rows.append((sel, split, label, cells))
    if text:
        return [('%-8s %-6s %-10s ' % r[:3]) + ' '.join('%7s' % c for c in r[3]) for r in rows]
    names, rules, subs = bench_header(3, ['unsat', 'sat', 'time'], first=2)
    out = [r'\begin{tabular}{lll' + 'rrr' * len(BENCHES) + '}', r'\toprule',
           r' & & & ' + names + r' \\', rules,
           r' & \textbf{Splitting} & \textbf{Under-approximation} & ' + subs + r' \\', r'\midrule']
    for i, (sel, split, label, cells) in enumerate(rows):
        c0 = r'\multirow{6}{*}{\rotatebox{90}{\textbf{%s}}}' % sel if i % 6 == 0 else ''
        c1 = r'\multirow{3}{*}{%s}' % split if i % 3 == 0 else ''
        out.append(' & '.join([c0, c1, label] + cells) + r' \\')
        if i % 6 == 2:
            out.append(r'\cmidrule{2-%d}' % (3 + 3 * len(BENCHES)))
        elif i % 6 == 5 and i != len(rows) - 1:
            out.append(r'\midrule')
    out += [r'\bottomrule', r'\end{tabular}']
    return out


T2_ORDER = ['JET-MsUA-Input-Largest-leaf', 'JET-MsUA-Input-ABT-leaf', 'JET-MsUA-Input-Largest-node',
            'JET-MsUA-Input-ABT-node', 'JET-MsUA-ReLU-Largest-leaf', 'JET-MsUA-ReLU-ABT-leaf',
            'JET-MsUA-ReLU-Largest-node', 'JET-MsUA-ReLU-ABT-node']


def table2(data, text=False):
    rows = []
    for name in T2_ORDER:
        cells = []
        for b, _ in BENCHES:
            f, p = scip_pct(data[b]['stats'][name])
            cells += [fmt_pct(f), fmt_pct(p)]
        rows.append((name[len('JET-'):], cells))
    if text:
        return ['%-26s ' % n + ' '.join('%7s' % c for c in cells) for n, cells in rows]
    names, rules, subs = bench_header(2, [], first=0)
    subs = ' & '.join([r'found\% & pruned\%'] * len(BENCHES))
    out = [r'\begin{tabular}{l' + 'rr' * len(BENCHES) + '}', r'\toprule', ' & ' + names + r' \\', rules,
           r'\textbf{Configuration} & ' + subs + r' \\', r'\midrule']
    tex = lambda c: c.replace('<', '$<$').replace('–', '--')
    out += [' & '.join([n] + [tex(c) for c in cells]) + r' \\' for n, cells in rows]
    out += [r'\bottomrule', r'\end{tabular}']
    return out


def table3_numbers(data):
    res = {}
    for sel in SELECTIONS:
        for b, _ in BENCHES:
            solved = [data[b]['jet'][jet_name(sp, sel, u)].solved for sp in SPLITS for u, _ in UNDERS]
            res[sel, b] = (min(solved), sum(solved) / len(solved), max(solved))
    return res


def table3(data, text=False):
    res = table3_numbers(data)
    if text:
        return ['%-8s ' % sel + ' '.join('%5d %6.1f %5d |' % res[sel, b] for b, _ in BENCHES) for sel in SELECTIONS]
    names, rules, subs = bench_header(3, ['worst', 'mean', 'best'], first=0)
    out = [r'\begin{tabular}{l' + 'rrr' * len(BENCHES) + '}', r'\toprule', ' & ' + names + r' \\', rules,
           r'\textbf{Variable Selection} & ' + subs + r' \\', r'\midrule']
    for sel in SELECTIONS:
        other = SELECTIONS[1 - SELECTIONS.index(sel)]
        cells = []
        for b, _ in BENCHES:
            for i, f in enumerate(('%d', '%.1f', '%d')):
                v, w = res[sel, b][i], res[other, b][i]
                cells.append((r'\textbf{%s}' % f if round(v, 1) > round(w, 1) else f) % v)
        out.append(' & '.join([sel] + cells) + r' \\')
    out += [r'\bottomrule', r'\end{tabular}']
    return out


T4_JET = ['JET-MsUA-Input-Largest-node', 'JET-MsUA-Input-ABT-node']


def table4(data, text=False):
    solvers = [s for s, _, _ in GENERIC + NNV]
    lines = []
    if not text:
        names, rules, subs = bench_header(3, ['solved', 'ratio', 'time'], first=0)
        lines = [r'\begin{tabular}{l' + 'rrr' * len(BENCHES) + '}', r'\toprule', ' & ' + names + r' \\', rules,
                 r'\textbf{Solver} & ' + subs + r' \\', r'\midrule']
    rk = {b: ranks([data[b]['solvers'][s].solved for s in solvers] + [data[b]['jet'][j].solved for j in T4_JET])
          for b, _ in BENCHES}
    for group in (solvers, T4_JET):
        for name in group:
            cells = []
            for b, _ in BENCHES:
                r = data[b]['jet'][name] if name in data[b]['jet'] else data[b]['solvers'][name]
                ratio = '%s%%' % half_up(100.0 * r.solved / data[b]['n'], 1)
                if text:
                    cells += [str(r.solved), ratio, fmt_time(r.time)]
                else:
                    cells += [hl(r.solved, rk[b]), hl(r.solved, rk[b], ratio.replace('%', r'\%')), fmt_time(r.time)]
            if text:
                lines.append('%-28s ' % name + ' '.join('%7s' % c for c in cells))
            else:
                lines.append(' & '.join([TEX_NAME.get(name, name)] + cells) + r' \\')
        if not text and group is solvers:
            lines.append(r'\midrule')
    if not text:
        lines += [r'\bottomrule', r'\end{tabular}']
    return lines


def table7(data, text=False):
    solvers = [s for s, _, _ in GENERIC + NNV]
    groups = [solvers, [n for n in JET if n.endswith(('Largest', 'Largest-leaf', 'Largest-node'))],
              [n for n in JET if 'ABT' in n]]
    get = lambda b, n: data[b]['jet'][n] if n in data[b]['jet'] else data[b]['solvers'][n]
    allnames = [n for g in groups for n in g]
    rk = {(b, c): ranks([getattr(get(b, n), c) for n in allnames]) for b, _ in BENCHES for c in ('unsat', 'sat')}
    lines = []
    tot_cells = []
    for b, _ in BENCHES:
        u, s, proved, conflicts = total(data[b])
        if proved < u:
            note(f'note: Total of {b}: {u} unsat = {d_n(data, b)} instances - {s} sat; '
                  f'{proved} of them are proved unsat by a solver with per-instance data', file=sys.stderr)
        if conflicts:
            note(f'warning: {b}: solvers disagree on {len(conflicts)} instances: {conflicts[:5]}', file=sys.stderr)
        tot_cells += [str(u), str(s), '(%d)' % data[b]['n']]
    if text:
        lines.append('%-28s ' % 'Total' + ' '.join('%7s' % c for c in tot_cells))
    else:
        names, rules, subs = bench_header(3, ['unsat', 'sat'], first=0)
        subs = ' & '.join([r'\textsc{unsat} & \textsc{sat} & \textbf{time}'] * len(BENCHES))
        lines = [r'\begin{tabular}{l' + 'rrr' * len(BENCHES) + '}', r'\toprule', ' & ' + names + r' \\', rules,
                 r'\textbf{Solver} & ' + subs + r' \\', r'\midrule',
                 ' & '.join([r'\textbf{Total}'] + tot_cells) + r' \\', r'\midrule']
    for gi, group in enumerate(groups):
        for name in group:
            cells = []
            for b, _ in BENCHES:
                r = get(b, name)
                if text:
                    cells += [str(r.unsat), str(r.sat), fmt_time(r.time)]
                else:
                    cells += [hl(r.unsat, rk[b, 'unsat']), hl(r.sat, rk[b, 'sat']), fmt_time(r.time)]
            if text:
                lines.append('%-28s ' % name + ' '.join('%7s' % c for c in cells))
            else:
                lines.append(' & '.join([TEX_NAME.get(name, name)] + cells) + r' \\')
        if not text and gi < len(groups) - 1:
            lines.append(r'\midrule')
    if not text:
        lines += [r'\bottomrule', r'\end{tabular}']
    return lines


CAPTIONS = {
    1: r"MsUA versus the midpoint strategy. Solved \textsc{unsat} and \textsc{sat} instances and average runtime (s) "
       r"over solved instances; ``--'': none solved.",
    2: r"SCIP analysis over the SCIP calls that completed. found\%: percentage of calls that returned a certified "
       r"counterexample. pruned\%: percentage of calls whose infeasibility proof pruned a subtree of the GPU search "
       r"or removed its unknown leaves. ``--'': no SCIP call completed.",
    3: r"Solved instances over the six configurations of each variable selection.",
    4: r"\textsc{solved} (\textsc{unsat} + \textsc{sat}), \textsc{ratio} = the percentage of the benchmark, "
       r"\textsc{time} (s) = average over solved; ``--'': none solved. The best and second-best numbers of solved "
       r"instances per benchmark are highlighted in green and yellow, respectively.",
    7: r"Solved \textsc{unsat} and \textsc{sat} instances and average runtime (s) over solved instances; ``--'': "
       r"none solved. Total: instances per benchmark. The best and second-best results per benchmark are "
       r"highlighted in green and yellow, respectively.",
}
BUILDERS = {1: table1, 2: table2, 3: table3, 4: table4, 7: table7}


# --------------------------------------------------------------------------------------------- check

# The numbers of the submitted paper, to check that the data and the script give them back.
PAPER_T1 = {  # (selection, split, under): {bench: (unsat, sat, time)}
    ('Largest', 'Input', 'Mid'): [(14, 49, 2.57), (6, 5, 7.55), (128, 19, 10.25), (371, 175, 2.20), (10, 13, 120.76)],
    ('Largest', 'Input', 'MsUA-leaf'): [(14, 49, 2.82), (6, 6, 11.90), (127, 43, 8.80), (369, 583, 1.47), (10, 16, 44.10)],
    ('Largest', 'Input', 'MsUA-node'): [(14, 49, 2.71), (6, 6, 3.74), (128, 44, 8.93), (371, 583, 1.49), (10, 16, 43.79)],
    ('Largest', 'ReLU', 'Mid'): [(8, 49, 2.41), (3, 3, 1.88), (0, 0, None), (205, 0, 0.53), (0, 0, None)],
    ('Largest', 'ReLU', 'MsUA-leaf'): [(8, 49, 2.66), (3, 4, 1.91), (0, 28, 0.49), (205, 605, 0.52), (0, 17, 13.00)],
    ('Largest', 'ReLU', 'MsUA-node'): [(8, 49, 1.86), (3, 4, 1.31), (0, 28, 0.47), (205, 606, 0.50), (0, 17, 12.96)],
    ('ABT', 'Input', 'Mid'): [(14, 49, 2.65), (6, 5, 8.40), (111, 6, 15.18), (376, 177, 1.76), (10, 12, 106.95)],
    ('ABT', 'Input', 'MsUA-leaf'): [(14, 49, 2.92), (6, 6, 4.36), (111, 43, 13.68), (376, 587, 1.25), (10, 16, 44.04)],
    ('ABT', 'Input', 'MsUA-node'): [(14, 49, 2.84), (6, 6, 2.75), (112, 43, 13.68), (376, 587, 1.24), (10, 16, 43.93)],
    ('ABT', 'ReLU', 'Mid'): [(8, 49, 2.55), (3, 6, 4.19), (19, 6, 4.30), (233, 0, 0.80), (1, 0, 18.99)],
    ('ABT', 'ReLU', 'MsUA-leaf'): [(8, 49, 2.79), (3, 6, 1.04), (19, 31, 1.68), (233, 618, 0.61), (1, 16, 22.73)],
    ('ABT', 'ReLU', 'MsUA-node'): [(8, 49, 1.99), (3, 6, 0.96), (33, 31, 9.00), (233, 620, 0.61), (1, 16, 22.80)],
}
PAPER_T2 = {
    'MsUA-Input-Largest-leaf': ['–', '–', '<0.01', '0', '0', '99.56', '–', '–', '–', '–'],
    'MsUA-Input-ABT-leaf': ['–', '–', '–', '–', '0', '77.14', '–', '–', '–', '–'],
    'MsUA-Input-Largest-node': ['<0.01', '6.02', '0.04', '31.32', '<0.01', '30.41', '0', '21.01', '–', '–'],
    'MsUA-Input-ABT-node': ['<0.01', '6.22', '0', '28.47', '0', '29.89', '0', '8.38', '–', '–'],
    'MsUA-ReLU-Largest-leaf': ['–', '–', '0', '2.14', '–', '–', '0', '0.09', '–', '–'],
    'MsUA-ReLU-ABT-leaf': ['–', '–', '0', '0.70', '0', '0.04', '0', '0.57', '–', '–'],
    'MsUA-ReLU-Largest-node': ['<0.01', '81.33', '0', '19.40', '0', '16.37', '0', '74.53', '–', '–'],
    'MsUA-ReLU-ABT-node': ['<0.01', '82.98', '0', '71.36', '0', '64.75', '0', '82.59', '0', '0'],
}
PAPER_T3 = {'Largest': [(57, 60.0, 63), (6, 9.2, 12), (0, 90.8, 172), (205, 713.0, 954), (0, 18.2, 26)],
            'ABT': [(57, 60.0, 63), (9, 10.3, 12), (25, 94.2, 155), (233, 736.0, 963), (1, 18.2, 26)]}
PAPER_T7 = {  # baselines (unsat, sat, time) per benchmark
    'Ibex': [(4, 6, 40.13), (0, 0, None), (0, 0, None), (64, 0, 0.92), (1, 0, 80.85)],
    'SCIP': [(6, 48, 2.11), (0, 0, None), (0, 0, None), (229, 413, 3.41), (0, 0, None)],
    'Z3': [(4, 16, 5.96), (0, 0, None), (0, 0, None), (0, 0, None), (2, 0, 269.70)],
    'αβ-CROWN': [(32, 49, 0.39), (6, 6, 5.16), (139, 47, 8.18), (423, 647, 1.00), (15, 17, 4.07)],
    'PyRAT': [(4, 49, 3.52), (1, 6, 4.21), (131, 41, 9.04), (357, 647, 1.07), (15, 17, 34.91)],
    'Marabou': [(0, 49, 0.02), (3, 6, 1.67), (115, 42, 8.34), (241, 639, 0.39), (7, 2, 79.33)],
}
PAPER_TOTAL = [(49, 49), (6, 6), (139, 47), (433, 647), (15, 17)]


def check(data):
    bad = []

    def cmp(what, got, want):
        if got != want:
            bad.append(f'{what}: data {got}, paper {want}')

    rt = lambda t: None if t is None else round(t, 2)
    for (sel, split, under), vals in PAPER_T1.items():
        name = jet_name(split, sel, under)
        for (b, p), (u, s, t) in zip(BENCHES, vals):
            r = data[b]['jet'][name]
            cmp(f'T1/T7 {name} {p}', (r.unsat, r.sat, rt(r.time)), (u, s, t))
    for name, vals in PAPER_T2.items():
        got = []
        for b, _ in BENCHES:
            f, pr = scip_pct(data[b]['stats']['JET-' + name])
            got += [fmt_pct(f), fmt_pct(pr)]
        cmp(f'T2 {name}', got, vals)
    res = table3_numbers(data)
    for sel, vals in PAPER_T3.items():
        for (b, p), v in zip(BENCHES, vals):
            cmp(f'T3 {sel} {p}', (res[sel, b][0], round(res[sel, b][1], 1), res[sel, b][2]), v)
    for name, vals in PAPER_T7.items():
        for (b, p), v in zip(BENCHES, vals):
            r = data[b]['solvers'][name]
            cmp(f'T4/T7 {name} {p}', (r.unsat, r.sat, rt(r.time)), v)
    for (b, p), v in zip(BENCHES, PAPER_TOTAL):
        u, s, _, _ = total(data[b])
        cmp(f'T7 Total {p}', (u, s), v)
    print('\n'.join(bad) if bad else 'all the numbers checked are those of the paper')
    print(f'({len(bad)} differences)')
    return not bad


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', help='write the LaTeX into this file instead of stdout')
    ap.add_argument('--text', action='store_true', help='plain text instead of LaTeX')
    ap.add_argument('--check', action='store_true', help='compare with the numbers of the paper')
    ap.add_argument('--verbose', action='store_true', help='print the notes on the data on stderr')
    ap.add_argument('--tables', default='1,2,3,4,7', help='which tables (default: 1,2,3,4,7)')
    args = ap.parse_args()
    global VERBOSE
    VERBOSE = args.verbose
    data = load_all()
    if args.check:
        sys.exit(0 if check(data) else 1)
    out = [] if args.text else [PREAMBLE]
    for t in (int(x) for x in args.tables.split(',')):
        body = BUILDERS[t](data, text=args.text)
        if args.text:
            out += [f'== Table {t}', *body, '']
        else:
            out += [f'% ---- Table {t} (generated by tables.py; do not edit by hand)',
                    r'\begin{table}[t]', r'\centering', r'\caption{%s}' % CAPTIONS[t], r'\label{tab:t%d}' % t,
                    r'\resizebox{\textwidth}{!}{%', *body, '}', r'\end{table}', '']
    text = '\n'.join(out)
    if args.out:
        with open(args.out, 'w') as f:
            f.write(text)
        print(f'written: {args.out}', file=sys.stderr)
    else:
        print(text)


if __name__ == '__main__':
    main()
