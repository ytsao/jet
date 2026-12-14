#!/usr/bin/env python3
"""Figures of the SCIP under-approximation for the paper: found % and prune %, one figure per benchmark.

For every benchmark directory (the CSV files of `analyze_scip.py`), only the configurations with `-under scip`:
  * node dimension (`<benchmark>_nodes.pdf`), the denominator is the number of nodes solved by SCIP:
      found % = sum scip_nodes_found / sum scip_nodes_solved
      prune % = sum (race_subtrees_pruned + race_subtrees_closed_after) / sum scip_nodes_solved
  * instance dimension (`<benchmark>_instances.pdf`), the denominator is the number of instances where SCIP
    solved at least one node:
      found % = #instances with scip_nodes_found > 0 / #instances with scip_nodes_solved > 0
      prune % = #instances with race_subtrees_pruned + race_subtrees_closed_after > 0
                / #instances with scip_nodes_solved > 0
The pruned subtrees are the nodes that SCIP closed and that served: during the search, while the GPU was still in
their subtree (`race_subtrees_pruned`), or at the end of the solving, where the unknown leaves of a subtree left
by the GPU are not counted (`race_subtrees_closed_after`; with `-scip_at leaf`, almost all of them, since the
GPU tests the point of an epsilon-box at once). `race_subtrees_closed_after` is only printed by turbo when no
counterexample is found (it is 0 otherwise).
A configuration without any node solved by SCIP has no percentage ("n/a"): a small cross at the baseline, and
"(n/a)" in the legend of the full-size figures; a percentage of 0 is a thin bar at the baseline.

Encoding: grouped bars, the groups found % and prune %, in each one bar per configuration at a fixed position;
the color is the split and `-scip_at` (input/node, relu/node, input/leaf, relu/leaf), solid without ABT,
hatched in the same color with ABT (`-jet_var_select abs` or `-relu_order abs`). The y axis of the node
dimension is symlog (linear below 1e-4 %), so that the small found % are visible next to the large prune %;
that of the instances is linear. Every value is also written to `scip_percentages.csv` (the table view).

Usage:
  python3 plot_scip.py <benchmark dir>... [--out figures] [--compact]
`--compact`: small panels for LaTeX subfigures (three per row), without title nor legend, and one shared
`legend.pdf` (say in the caption that a cross marks a configuration without node solved by SCIP).
Needs matplotlib, and analyze_scip.py in the same directory. Reads the CSV files only.
"""
import argparse
import csv
import os
import sys

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from analyze_scip import load_config, options_of, to_int  # noqa: E402

# The categorical palette (validated: lightness, chroma, CVD separation), in a fixed order.
COLORS = {('input', 'node'): '#2a78d6', ('relu', 'node'): '#eb6834',
          ('input', 'leaf'): '#1baf7a', ('relu', 'leaf'): '#eda100'}
ORDER = [('input', 'node', False), ('input', 'node', True), ('relu', 'node', False), ('relu', 'node', True),
         ('input', 'leaf', False), ('input', 'leaf', True), ('relu', 'leaf', False), ('relu', 'leaf', True)]
INK = '#1f1f1e'
MUTED = '#6b6a65'
GRID = '#e4e3de'


def describe(inst):
    """(split, scip_at, abs) of a configuration, from the command line of turbo; None without -under scip."""
    cl = next((r['command_line'] for r in inst.values() if r['command_line']), '')
    o = options_of(cl)
    if o.get('-under') != 'scip':
        return None
    split = o.get('-split_on', 'input')
    split = 'relu' if split in ('relu', 'mixed') else 'input'
    at = o.get('-scip_at', 'node')
    abt = o.get('-jet_var_select') == 'abs' or o.get('-relu_order') == 'abs'
    return split, at, abt


def percentages(inst):
    def s(k):
        return sum(to_int(r['stats'].get(k)) for r in inst.values())

    def n(k):
        return sum(1 for r in inst.values() if to_int(r['stats'].get(k)) > 0)

    def useful(r):
        """The nodes closed by SCIP that served: pruned during the search, or closed after (reconciliation)."""
        return to_int(r['stats'].get('race_subtrees_pruned')) + to_int(r['stats'].get('race_subtrees_closed_after'))

    solved, solved_i = s('scip_nodes_solved'), n('scip_nodes_solved')
    pruned = sum(useful(r) for r in inst.values())
    pruned_i = sum(1 for r in inst.values() if useful(r) > 0)
    nodes = None if solved == 0 else (100.0 * s('scip_nodes_found') / solved, 100.0 * pruned / solved)
    insts = None if solved_i == 0 else (100.0 * n('scip_nodes_found') / solved_i, 100.0 * pruned_i / solved_i)
    return {'nodes': nodes, 'instances': insts, 'solved': solved, 'solved_instances': solved_i,
            'found': s('scip_nodes_found'), 'pruned': pruned,
            'pruned_during': s('race_subtrees_pruned'), 'closed_after': s('race_subtrees_closed_after'),
            'unknowns_removed': s('race_unknowns_removed'),
            'found_instances': n('scip_nodes_found'), 'pruned_instances': pruned_i,
            'instances_total': len(inst)}


def label_of(key):
    split, at, abt = key
    return f'{split}, {at}' + (', ABT' if abt else '')


def style_rc(compact):
    plt.rcParams.update({'font.size': 7 if compact else 8, 'font.family': 'serif', 'axes.edgecolor': MUTED,
                         'axes.labelcolor': INK, 'xtick.color': MUTED, 'ytick.color': MUTED,
                         'pdf.fonttype': 42, 'hatch.linewidth': 0.6})


def lighten(hex_color, amount=0.72):
    """The color mixed with white (the fill of the hatched ABT bars)."""
    r, g, b = (int(hex_color[i:i + 2], 16) for i in (1, 3, 5))
    return '#%02x%02x%02x' % tuple(round(c + (255 - c) * amount) for c in (r, g, b))

# `hatchcolor` exists from matplotlib 3.10; before, the hatch takes the color of the edge.
HAS_HATCHCOLOR = hasattr(Patch, 'set_hatchcolor')


def bar_style(key):
    split, at, abt = key
    color = COLORS[(split, at)]
    if abt:
        if HAS_HATCHCOLOR:
            return dict(facecolor=lighten(color), hatch='////', hatchcolor=color, edgecolor='white', linewidth=0.5)
        return dict(facecolor=lighten(color), hatch='////', edgecolor=color, linewidth=0.5)
    return dict(facecolor=color, edgecolor='white', linewidth=0.5)

def write_legend(out):
    """`legend.pdf`: the legend of all the configurations, shared by the panels of `--compact`."""
    style_rc(True)
    handles = [Patch(label=label_of(k), **bar_style(k)) for k in ORDER]
    fig = plt.figure(figsize=(6.5, 0.4))
    fig.legend(handles=handles, loc='center', ncol=4, frameon=False, fontsize=7, handlelength=1.6,
               handleheight=1.0, columnspacing=1.5)
    path = os.path.join(out, 'legend.pdf')
    fig.savefig(path, bbox_inches='tight')
    fig.savefig(path[:-4] + '.png', dpi=200, bbox_inches='tight')
    plt.close(fig)
    return path


def plot(bench, series, dim, out, compact=False):
    """Grouped bars: the groups found % and prune %, in each the eight configurations at fixed positions
    (`ORDER`), so that a configuration has the same place and color in every panel."""
    style_rc(compact)
    fig, ax = plt.subplots(figsize=(1.75, 1.55) if compact else (3.4, 2.9))
    n = len(ORDER)
    group_w = 0.84
    w = group_w / n
    nodes = dim == 'nodes'
    # The height of a zero bar, so that 0 % is visible (a thin bar at the baseline) and differs from n/a.
    zero_h = 6e-6 if nodes else 0.6
    handles = []
    for i, key in enumerate(ORDER):
        style = bar_style(key)
        name = label_of(key)
        present = key in series and series[key][dim] is not None
        if not present:
            name += ' (n/a)'
        handles.append(Patch(label=name, alpha=1.0 if present else 0.4, **style))
        for g in (0, 1):
            x = g - group_w / 2 + (i + 0.5) * w
            if not present:
                # n/a: no node solved by SCIP (or the configuration was not run).
                ax.text(x, 0, '\u00d7', ha='center', va='bottom', fontsize=4.5 if compact else 6, color=MUTED)
                continue
            v = series[key][dim][g]
            ax.bar(x, v if v > 0 else zero_h, width=w, zorder=3, **style)
    if nodes:
        # The found % of the nodes are tiny next to their prune %: symlog, linear below 1e-4 %.
        ax.set_yscale('symlog', linthresh=1e-4, linscale=0.5)
        ax.set_ylim(0, 100)
        ax.set_yticks([0, 1e-4, 1e-3, 1e-2, 1e-1, 1, 10, 100])
        ax.set_yticklabels(['0', '$10^{-4}$', '$10^{-3}$', '0.01', '0.1', '1', '10', '100'])
    else:
        ax.set_ylim(0, 103)
        ax.set_yticks([0, 25, 50, 75, 100])
    ax.set_xlim(-0.5, 1.5)
    ax.set_xticks([0, 1])
    ax.set_xticklabels(['found %', 'pruned %'], color=INK)
    ax.tick_params(axis='x', length=0)
    if compact:
        ax.set_ylabel('% of nodes' if nodes else '% of instances')
    else:
        ax.set_ylabel('% of nodes solved by SCIP' if nodes else '% of instances (SCIP solved a node)')
    ax.grid(axis='y', color=GRID, linewidth=0.6, zorder=0)
    ax.set_axisbelow(True)
    for side in ('top', 'right'):
        ax.spines[side].set_visible(False)
    if not compact:
        # `--compact`: no title (the subcaption names the benchmark) and the shared `legend.pdf`.
        ax.set_title(bench.replace('_', r'\_') if plt.rcParams['text.usetex'] else bench, color=INK, fontsize=9)
        ax.legend(handles=handles, loc='upper center', bbox_to_anchor=(0.5, -0.12), ncol=2, frameon=False,
                  fontsize=7, handlelength=1.6, handleheight=1.0, columnspacing=1.2)
    fig.tight_layout()
    path = os.path.join(out, f'{bench}_{dim}.pdf')
    fig.savefig(path, bbox_inches='tight')
    fig.savefig(path[:-4] + '.png', dpi=200, bbox_inches='tight')
    plt.close(fig)
    return path


def bench_name(d):
    return os.path.basename(os.path.normpath(d))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('benchmarks', nargs='+', help='benchmark directories (their *.csv)')
    ap.add_argument('--out', default='figures', help='output directory (default: figures)')
    ap.add_argument('--compact', action='store_true',
                    help='small panels (1.75 x 1.55 in) without title nor legend, for subfigures of a third of the '
                         'text width, and a shared legend.pdf')
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    rows = []
    for d in args.benchmarks:
        bench = bench_name(d)
        series = {}
        for f in sorted(os.listdir(d)):
            if not f.endswith('.csv'):
                continue
            name, inst = load_config(os.path.join(d, f))
            if inst is None:
                continue
            key = describe(inst)
            if key is None:
                continue
            if key in series:
                print(f'WARNING: {bench}: two configurations for {label_of(key)}, {name} is ignored')
                continue
            p = percentages(inst)
            series[key] = p
            rows.append(dict(benchmark=bench, config=name, split=key[0], scip_at=key[1], abt=key[2],
                             instances=p['instances_total'], nodes_solved=p['solved'], nodes_found=p['found'],
                             subtrees_pruned=p['pruned'], pruned_during=p['pruned_during'],
                             closed_after=p['closed_after'], unknowns_removed=p['unknowns_removed'],
                             found_pct_nodes='' if p['nodes'] is None else f"{p['nodes'][0]:.6g}",
                             prune_pct_nodes='' if p['nodes'] is None else f"{p['nodes'][1]:.6g}",
                             instances_solved=p['solved_instances'], instances_found=p['found_instances'],
                             instances_pruned=p['pruned_instances'],
                             found_pct_instances='' if p['instances'] is None else f"{p['instances'][0]:.6g}",
                             prune_pct_instances='' if p['instances'] is None else f"{p['instances'][1]:.6g}"))
        if not series:
            print(f'{bench}: no configuration with -under scip')
            continue
        for dim in ('nodes', 'instances'):
            print('written:', plot(bench, series, dim, args.out, args.compact))
    if args.compact:
        print('written:', write_legend(args.out))
    if rows:
        path = os.path.join(args.out, 'scip_percentages.csv')
        with open(path, 'w', newline='') as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
            w.writeheader()
            w.writerows(rows)
        print('written:', path)


if __name__ == '__main__':
    main()
