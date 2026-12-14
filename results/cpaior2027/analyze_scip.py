#!/usr/bin/env python3
"""Analysis of the JET campaigns with and without SCIP (read-only: no file of the campaigns is changed).

Input: the CSV files of a benchmark (one per configuration, as in paper_results/CPAIOR/<benchmark>/), whose
log column holds the output of turbo (a Python list of lines with the `%%%nnv-stat: key=value` lines).

Usage:
  python3 analyze_scip.py <benchmark dir or CSV files>...                      summary of every configuration
  python3 analyze_scip.py <dir> --pair <config without SCIP> <config with SCIP>  + comparison, instance by instance
  python3 analyze_scip.py <dir> --out <dir>                                    + per_instance.csv, transitions.csv
  python3 analyze_scip.py <dir> --only scip                                    only the configurations whose name contains "scip"

A configuration is named by its CSV file without `.csv` (e.g. sym-jet-scip-abs-relu-gpu-safenlp_2024-v2);
--pair accepts any unambiguous substring of the names. Only the standard library is needed.

Who found a counterexample (column `sat_by`):
  * candidates: `jet_cand_found > 0` (the GPU found it; when the GPU and SCIP both find one, the GPU's is kept);
  * scip: the log says "the counterexample was found by SCIP", or `scip_found_by` is not `none` and the GPU found
    none; `scip_cex_path` tells how (exact, float, relaxed, outside);
  * other: the strict test of a leaf (or `-jet_leaf_check lenient`).
Anomalies (column `anomaly`): `killed` (srun "Killed"), `oom` (out of memory), `no_stats` (turbo printed no
statistics: a crash or a kill), `overrun` (time > timeout + 5 s).
"""
import argparse
import ast
import csv
import os
import re
import signal
import statistics
import sys

signal.signal(signal.SIGPIPE, signal.SIG_DFL)  # `| head` ends the script quietly
from collections import Counter, defaultdict

csv.field_size_limit(sys.maxsize)

STAT_RE = re.compile(r'%%%(?:nnv|mzn)-stat: ([A-Za-z0-9_]+)=(.*)')

SCIP_KEYS = [
    'scip_nodes_sent', 'scip_nodes_received', 'scip_nodes_solved', 'scip_nodes_found', 'scip_nodes_closed',
    'scip_nodes_none', 'scip_nodes_limit', 'scip_nodes_uncertified', 'scip_nodes_unsupported', 'scip_nodes_failed',
    'scip_nodes_cancelled', 'scip_nodes_dropped',
    'scip_solutions_exact', 'scip_solutions_float', 'scip_solutions_relaxed', 'scip_solutions_outside',
    'scip_counterexamples_exact', 'scip_counterexamples_float', 'scip_counterexamples_relaxed',
    'scip_counterexamples_outside',
    'race_subtrees_pruned', 'race_nodes_cancelled', 'race_subtrees_recorded', 'race_subtrees_closed_after',
    'race_unknowns_removed', 'race_records_lost',
    'jet_cand_found', 'jet_cand_found_middle', 'jet_cand_found_forms_corner', 'jet_cand_found_grad_corner',
]
EXPORT_KEYS = ['nodes', 'num_unknowns', 'scip_workers', 'scip_time_ms', 'scip_found_by'] + SCIP_KEYS


def to_int(v):
    try:
        return int(float(v))
    except (TypeError, ValueError):
        return 0


def to_float(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return float('nan')


def parse_log(text):
    """The lines of the log column: a Python list (as written by dump.py), else plain text."""
    if text is None:
        return []
    text = text.strip()
    if text.startswith('['):
        try:
            v = ast.literal_eval(text)
            if isinstance(v, list):
                return [str(x) for x in v]
        except (ValueError, SyntaxError):
            pass
    return text.splitlines()


def find_log_column(header, first_row):
    """The column of the log of turbo: the one with `nnv-stat` lines (`unknowns` in dump.py's CSV)."""
    for c in header:
        if 'nnv-stat' in (first_row.get(c) or '') or 'mzn-stat' in (first_row.get(c) or ''):
            return c
    return 'unknowns' if 'unknowns' in header else None


def load_config(path):
    name = os.path.basename(path)[:-4] if path.endswith('.csv') else os.path.basename(path)
    with open(path, newline='') as f:
        reader = csv.DictReader(f)
        rows = list(reader)
        header = reader.fieldnames or []
    if not rows or 'status' not in header:
        return name, None
    log_col = find_log_column(header, rows[0])
    if log_col is None:
        return name, None
    out = {}
    for r in rows:
        lines = parse_log(r.get(log_col))
        stats = {}
        scip_msg = False
        killed = oom = False
        for l in lines:
            m = STAT_RE.match(l)
            if m:
                stats[m.group(1)] = m.group(2).strip().strip('"')
                continue
            if 'counterexample was found by SCIP' in l:
                scip_msg = True
            if re.search(r'task \d+: Killed', l):
                killed = True
            if 'Out Of Memory' in l or 'oom_kill' in l or 'oom-kill' in l:
                oom = True
        key = (r.get('network_filename', ''), r.get('vnnlib_filename', ''))
        status = (r.get('status') or '').strip()
        time = to_float(r.get('time'))
        timeout = to_float(r.get('timeout'))
        sat_by = ''
        if status == 'SATISFIED':
            if to_int(stats.get('jet_cand_found')) > 0:
                sat_by = 'candidates'
            elif scip_msg or stats.get('scip_found_by', 'none') not in ('none', ''):
                sat_by = 'scip'
            else:
                sat_by = 'other'
        anomaly = []
        if oom:
            anomaly.append('oom')
        if killed:
            anomaly.append('killed')
        if 'solveTime' not in stats and 'nodes' not in stats:
            anomaly.append('no_stats')
        if time == time and timeout == timeout and time > timeout + 5:
            anomaly.append('overrun')
        out[key] = dict(net=key[0], prop=key[1], status=status, time=time, timeout=timeout, stats=stats,
                        sat_by=sat_by, scip_cex_path=stats.get('scip_found_by', '') if sat_by == 'scip' else '',
                        anomaly='+'.join(anomaly), command_line=stats.get('command_line', ''))
    return name, out


def options_of(command_line):
    toks = command_line.split()
    opts = {}
    i = 0
    is_opt = lambda t: t.startswith('-') and not t[1:2].isdigit() and not t[1:2] == '.'
    while i < len(toks):
        t = toks[i]
        if is_opt(t):
            if i + 1 < len(toks) and not is_opt(toks[i + 1]) and '/' not in toks[i + 1]:
                opts[t] = toks[i + 1]
                i += 2
                continue
            opts[t] = True
        i += 1
    return opts


def median(xs):
    xs = [x for x in xs if x == x]
    return statistics.median(xs) if xs else float('nan')


def summarize(name, inst):
    print('=' * 100)
    print(name, f'({len(inst)} instances)')
    st = Counter(r['status'] for r in inst.values())
    print('  status:', dict(sorted(st.items())))
    sat_by = Counter(r['sat_by'] for r in inst.values() if r['status'] == 'SATISFIED')
    print('  SAT found by:', dict(sorted(sat_by.items())))
    paths = Counter(r['scip_cex_path'] for r in inst.values() if r['sat_by'] == 'scip')
    if paths:
        print('  SAT by SCIP, path:', dict(paths))
    an = Counter(a for r in inst.values() if r['anomaly'] for a in r['anomaly'].split('+'))
    if an:
        print('  anomalies:', dict(an))
    cl = next((r['command_line'] for r in inst.values() if r['command_line']), '')
    o = options_of(cl)
    print('  options: under=%s split_on=%s var_select=%s relu_order=%s candidates=%s scip_threads=%s timeout=%s' % (
        o.get('-under'), o.get('-split_on'), o.get('-jet_var_select'), o.get('-relu_order'),
        o.get('-jet_candidates', False), o.get('-scip_threads'), o.get('-timeout_s', o.get('-t'))))
    if o.get('-under') == 'scip' or any('scip_nodes_sent' in r['stats'] for r in inst.values()):
        print('  %-32s %12s %18s' % ('statistic', 'total', 'instances > 0'))
        for k in SCIP_KEYS:
            vals = [to_int(r['stats'].get(k)) for r in inst.values()]
            if any(k in r['stats'] for r in inst.values()):
                print('  %-32s %12d %18d' % (k, sum(vals), sum(v > 0 for v in vals)))
        act = [r for r in inst.values() if to_int(r['stats'].get('scip_nodes_sent')) > 0]
        print('  instances with nodes sent to SCIP: %d, status %s' % (
            len(act), dict(Counter(r['status'] for r in act))))


def compare(a_name, A, b_name, B):
    print('=' * 100)
    print(f'COMPARISON  A = {a_name}\n            B = {b_name}')
    oa = options_of(next((r['command_line'] for r in A.values() if r['command_line']), ''))
    ob = options_of(next((r['command_line'] for r in B.values() if r['command_line']), ''))
    diff = {k: (oa.get(k), ob.get(k)) for k in sorted(set(oa) | set(ob)) if oa.get(k) != ob.get(k)}
    print('  options that differ (A, B):')
    for k, v in diff.items():
        print(f'    {k:24s} {str(v[0]):>12s}  {str(v[1]):>12s}')
    if '-jet_candidates' in diff:
        print('  WARNING: -jet_candidates differs: a change of the SAT answers is not due to SCIP alone.')
    common = sorted(set(A) & set(B))
    print(f'  instances in both: {len(common)} (only A: {len(set(A) - set(B))}, only B: {len(set(B) - set(A))})')
    trans = Counter((A[k]['status'], B[k]['status']) for k in common)
    print('  status changes (A -> B):')
    for (sa, sb), n in sorted(trans.items()):
        if sa != sb:
            by = Counter(B[k]['sat_by'] for k in common if A[k]['status'] == sa and B[k]['status'] == sb and sb == 'SATISFIED')
            print(f'    {sa:15s} -> {sb:15s} {n:6d}' + (f'   SAT by {dict(by)}' if by else ''))
    for s in ('SATISFIED', 'UNSATISFIABLE'):
        ks = [k for k in common if A[k]['status'] == s and B[k]['status'] == s]
        if ks:
            ta = [A[k]['time'] for k in ks]
            tb = [B[k]['time'] for k in ks]
            print(f'  {s} in both ({len(ks)}): time sum {sum(ta):.1f} s -> {sum(tb):.1f} s, '
                  f'median {median(ta):.3f} s -> {median(tb):.3f} s')
    return [dict(net=k[0], prop=k[1], status_A=A[k]['status'], status_B=B[k]['status'], time_A=A[k]['time'],
                 time_B=B[k]['time'], sat_by_B=B[k]['sat_by'])
            for k in common if A[k]['status'] != B[k]['status']]


def resolve(name, configs):
    if name in configs:
        return name
    hits = [c for c in configs if name in c]
    if len(hits) == 1:
        return hits[0]
    sys.exit(f'--pair {name!r}: ' + ('no configuration' if not hits else 'ambiguous: ' + ', '.join(hits)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='+', help='benchmark directories (their *.csv) or CSV files')
    ap.add_argument('--pair', nargs=2, action='append', default=[], metavar=('A', 'B'),
                    help='compare A (e.g. without SCIP) with B (with SCIP), instance by instance; repeatable')
    ap.add_argument('--only', help='only the configurations whose name contains this string')
    ap.add_argument('--out', help='directory where per_instance.csv and transitions.csv are written')
    args = ap.parse_args()

    files = []
    for p in args.inputs:
        if os.path.isdir(p):
            files += sorted(os.path.join(p, f) for f in os.listdir(p) if f.endswith('.csv'))
        else:
            files.append(p)
    configs = {}
    for f in files:
        name, inst = load_config(f)
        if inst is None:
            print(f'(skipped {os.path.basename(f)}: not a JET result file)')
            continue
        configs[name] = inst
    shown = {n: v for n, v in configs.items() if not args.only or args.only in n}
    for n in sorted(shown):
        summarize(n, shown[n])
    transitions = []
    for a, b in args.pair:
        a, b = resolve(a, configs), resolve(b, configs)
        for t in compare(a, configs[a], b, configs[b]):
            transitions.append(dict(A=a, B=b, **t))

    if args.out:
        os.makedirs(args.out, exist_ok=True)
        p = os.path.join(args.out, 'per_instance.csv')
        with open(p, 'w', newline='') as f:
            w = csv.writer(f)
            w.writerow(['config', 'network', 'vnnlib', 'status', 'time', 'timeout', 'sat_by', 'anomaly'] + EXPORT_KEYS)
            for n in sorted(shown):
                for r in shown[n].values():
                    w.writerow([n, r['net'], r['prop'], r['status'], r['time'], r['timeout'], r['sat_by'], r['anomaly']]
                               + [r['stats'].get(k, '') for k in EXPORT_KEYS])
        print(f'\nwritten: {p}')
        if transitions:
            p = os.path.join(args.out, 'transitions.csv')
            with open(p, 'w', newline='') as f:
                w = csv.DictWriter(f, fieldnames=list(transitions[0].keys()))
                w.writeheader()
                w.writerows(transitions)
            print(f'written: {p}')


if __name__ == '__main__':
    main()
