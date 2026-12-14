#!/usr/bin/env python3
"""Collect the per-instance results of a PyRAT campaign into <OUTPUT_DIR>/summary.csv.

Usage: python3 make_summary.py <OUTPUT_DIR> <instances.csv>

Rows follow the order of instances.csv. Result values:
  sat / unsat / unknown / timeout  verdict of PyRAT (VNN-COMP format, from add_result.pyc)
  timeout                          also used when the outer `timeout` killed PyRAT (exit 124 or 137)
  error                            PyRAT crashed or produced no usable result (see the note column and run.log)
  not_run                          the instance has not been run (yet), or the job was killed mid-run
"""
import csv
import re
import sys
from collections import Counter
from pathlib import Path

VERDICTS = ("sat", "unsat", "timeout", "unknown")
TIME_RE = re.compile(r"Time = ([0-9.]+) ?s")
COLUMNS = [
    "idx", "category", "onnx", "vnnlib", "timeout", "result",
    "wall_time_s", "pyrat_time_s", "prepare_time_s", "exit_code",
    "exceeded_timeout", "host", "instance_dir", "note",
]


def read_status(path):
    """Reads the key=value lines written by run_instance_pyrat.sh (several notes are joined)."""
    status, notes = {}, []
    for line in path.read_text().splitlines():
        if "=" not in line:
            continue
        key, value = line.split("=", 1)
        if key == "note":
            notes.append(value)
        else:
            status[key] = value
    status["note"] = "; ".join(notes)
    return status


def read_text(path):
    try:
        return path.read_text(errors="replace")
    except OSError:
        return ""


def pyrat_time(inst_dir):
    """Analysis time reported by PyRAT itself (does not include Python start-up or parsing)."""
    for name in ("analysis_result.txt", "run.log"):
        matches = TIME_RE.findall(read_text(inst_dir / name))
        if matches:
            return matches[-1]
    return ""


def classify(status, inst_dir):
    if status is None:
        return "not_run", "no output for this instance"
    if "run_exit_code" not in status:
        return "not_run", status["note"] or "run did not finish (job killed?)"
    rc = int(status["run_exit_code"])
    if rc in (124, 137):
        return "timeout", "killed by the outer timeout (exit {})".format(rc)
    words = read_text(inst_dir / "result.txt").split()
    verdict = words[0].lower() if words else ""
    if rc != 0:
        # add_result.pyc writes "unknown" when PyRAT left no result, so a crash would look like "unknown".
        if verdict in ("sat", "unsat"):
            return verdict, "PyRAT exited with {} after writing its result".format(rc)
        return "error", "PyRAT exited with {}; see run.log. {}".format(rc, status["note"]).strip()
    if verdict in VERDICTS:
        return verdict, status["note"]
    if "Could not find the counterexample file" in read_text(inst_dir / "add_result.log"):
        return "error", "PyRAT answered UNSAFE but wrote no counterexample"
    return "error", "no result; see run.log and add_result.log. {}".format(status["note"]).strip()


def strip_suffix(name, suffix):
    return name[: -len(suffix)] if name.endswith(suffix) else name


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    out_dir = Path(sys.argv[1])
    instances_csv = Path(sys.argv[2])

    # Index the finished instances by (onnx, vnnlib) as written in instances.csv.
    statuses = {}
    for status_file in sorted((out_dir / "instances").glob("*/status.txt")):
        status = read_status(status_file)
        statuses[(status.get("onnx"), status.get("vnnlib"))] = (status, status_file.parent)

    rows = []
    with instances_csv.open(newline="") as f:
        lines = [line for line in csv.reader(f) if line and line[0].strip()]
    for idx, line in enumerate(lines, start=1):
        onnx, vnnlib, timeout = (cell.strip() for cell in line[:3])
        status, inst_dir = statuses.get((onnx, vnnlib), (None, None))
        if inst_dir is None:
            name = "{:04d}_{}__{}".format(
                idx, strip_suffix(Path(onnx).name, ".onnx"), strip_suffix(Path(vnnlib).name, ".vnnlib"))
            inst_dir = out_dir / "instances" / name
        result, note = classify(status, inst_dir)
        status = status or {}
        wall = status.get("wall_time", "")
        exceeded = ""
        if wall and timeout:
            exceeded = "yes" if float(wall) > float(timeout) else "no"
        rows.append({
            "idx": idx,
            "category": status.get("category", ""),
            "onnx": onnx,
            "vnnlib": vnnlib,
            "timeout": timeout,
            "result": result,
            "wall_time_s": wall,
            "pyrat_time_s": pyrat_time(inst_dir),
            "prepare_time_s": status.get("prepare_time", ""),
            "exit_code": status.get("run_exit_code", ""),
            "exceeded_timeout": exceeded,
            "host": status.get("host", ""),
            "instance_dir": str(inst_dir.relative_to(out_dir)),
            "note": note,
        })

    summary = out_dir / "summary.csv"
    with summary.open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=COLUMNS)
        writer.writeheader()
        writer.writerows(rows)

    counts = Counter(row["result"] for row in rows)
    print("Wrote {} ({} instances)".format(summary, len(rows)))
    for result in ("sat", "unsat", "timeout", "unknown", "error", "not_run"):
        print("  {:<8} {}".format(result, counts.get(result, 0)))


if __name__ == "__main__":
    main()
