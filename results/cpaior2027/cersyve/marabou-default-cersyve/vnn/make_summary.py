#!/usr/bin/env python3
"""Collect the per-instance results of a Marabou campaign into <OUTPUT_DIR>/summary.csv.

Usage: python3 make_summary.py <OUTPUT_DIR> <instances.csv>

Rows follow the order of instances.csv. Result values:
  sat / unsat / unknown / timeout  answer of Marabou (VNN-COMP format, see result.txt)
  timeout                          also used when the outer `timeout` killed Marabou
  error                            Marabou crashed, was killed early (e.g. out of memory) or answered ERROR
  not_run                          the instance has not been run (yet), or the job was killed mid-run
"""
import csv
import sys
from collections import Counter
from pathlib import Path

VERDICTS = ("sat", "unsat", "timeout", "unknown")
COLUMNS = [
    "idx", "category", "onnx", "vnnlib", "timeout", "result",
    "wall_time_s", "marabou_time_s", "exit_code",
    "exceeded_timeout", "host", "instance_dir", "note",
]


def read_status(path):
    """Reads the key=value lines written by run_instance_marabou.sh (several notes are joined)."""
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


def marabou_time(inst_dir):
    """Total time reported in Marabou's summary file (whole seconds, parsing included)."""
    fields = read_text(inst_dir / "marabou_summary.txt").split()
    return fields[1] if len(fields) >= 2 else ""


def error_message(inst_dir):
    """Marabou's error message ("Caught a ... error") or the last line of run.log."""
    lines = [line.strip() for line in read_text(inst_dir / "run.log").splitlines() if line.strip()]
    for line in reversed(lines):
        if line.startswith("Caught a"):
            return line[:200]
    return lines[-1][:200] if lines else "run.log is empty"


def classify(status, inst_dir):
    if status is None:
        return "not_run", "no output for this instance"
    if "run_exit_code" not in status:
        return "not_run", status["note"] or "run did not finish (job killed?)"
    rc = int(status["run_exit_code"])
    if rc < 0:
        return "error", status["note"]
    if rc == 124:
        return "timeout", "killed by the outer timeout"
    if rc == 137:
        wall = float(status.get("wall_time", 0))
        if wall >= float(status.get("hard_limit", 0)):
            return "timeout", "killed by the outer timeout (SIGKILL)"
        return "error", "killed by SIGKILL after {:.0f} s, probably out of memory".format(wall)
    words = read_text(inst_dir / "result.txt").split()
    verdict = words[0].lower() if words else ""
    if rc != 0:
        if verdict in ("sat", "unsat"):
            return verdict, "Marabou exited with {} after answering".format(rc)
        return "error", "Marabou exited with {}: {}".format(rc, error_message(inst_dir))
    if verdict == "sat" and len(words) == 1:
        return "sat", "no counterexample found in run.log"
    if verdict in VERDICTS:
        return verdict, status["note"]
    if verdict == "error":
        return "error", "Marabou answered {}".format(status.get("marabou_result", "ERROR"))
    return "error", "no result: {}".format(error_message(inst_dir))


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
            "marabou_time_s": marabou_time(inst_dir),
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
