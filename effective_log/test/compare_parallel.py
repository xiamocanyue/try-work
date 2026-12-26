"""Compare two test_sink_parallel builds. Run from any writable directory."""
import csv
import statistics
import subprocess
import sys
from pathlib import Path


def run(exe, delay=None):
    args = [str(exe.resolve())]
    if delay is not None:
        args.append(str(delay))
    p = subprocess.run(args, capture_output=True, text=True, timeout=30)
    print(exe.name, p.stdout.strip(), flush=True)
    result = dict(field.split("=") for field in p.stdout.split())
    if delay is None:
        expected = int(exe == after)
        if p.returncode != 1 - expected or result.get("overlap") != str(expected):
            raise RuntimeError("unexpected overlap result: " + p.stderr)
    elif p.returncode or result.get("verified") != "30000":
        raise RuntimeError("verification failed: " + p.stderr)
    return result


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: python compare_parallel.py BEFORE AFTER NEW_RESULTS.csv")
    before, after, output = map(Path, sys.argv[1:])
    for exe in (before, after):
        run(exe)
    with output.open("x", newline="") as fp:
        writer = csv.DictWriter(fp, fieldnames="version round verified chunks delay_ms wait_us us logs_s".split())
        writer.writeheader()
        for delay in (0, 2):
            times = {before: [], after: []}
            for n in range(7):  # round zero warms up both builds
                for exe in ((before, after) if n % 2 else (after, before)):
                    row = run(exe, delay)
                    writer.writerow(dict(row, version="before" if exe == before else "after", round=n))
                    fp.flush()
                    if n:
                        times[exe].append(int(row["us"]))
            old, new = (statistics.median(times[e]) for e in (before, after))
            print(f"{delay} ms: {old} -> {new} us, throughput {(old/new-1):+.2%}", flush=True)
