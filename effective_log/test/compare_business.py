"""Run a paired, normal-I/O benchmark of two test_sink_parallel binaries."""
import csv
import statistics
import subprocess
import sys
from pathlib import Path


def run(exe, kind, size):
    result = subprocess.run([str(exe.resolve()), kind, str(size)], timeout=45,
                            check=True, capture_output=True, text=True)
    fields = dict(token.split("=") for token in result.stdout.split())
    if fields["verified"] != "30000" or fields["wait_us"] != "0":
        raise RuntimeError(result.stdout)
    return fields


def report(rows):
    for version in ("before", "after"):
        group = [row for row in rows if row["version"] == version and int(row["round"])]
        def median(key):
            return statistics.median(int(row[key]) for row in group)
        ratio = statistics.median(int(r["compressed"]) / int(r["raw"]) for r in group)
        print(f"{group[0]['kind']} {group[0]['size']} {version} n={len(group)} "
              f"submit={3e10/median('submit_us'):.0f}/s e2e={3e10/median('us'):.0f}/s "
              f"p50/p95/p99={median('p50_ns')}/{median('p95_ns')}/{median('p99_ns')}ns "
              f"compressed/raw={ratio:.2%}", flush=True)


if __name__ == "__main__":
    if len(sys.argv) != 4 and sys.argv[4:] != ["--main-only"]:
        sys.exit("usage: python compare_business.py BEFORE AFTER NEW_RESULTS.csv [--main-only]")
    before, after, output = map(Path, sys.argv[1:4])
    versions = [("before", before), ("after", after)]
    cases = [("business", size) for size in (190, 64, 120, 256, 512, 1024)] + [("random", 190)]
    if "--main-only" in sys.argv:
        cases = cases[:1]
    with output.open("x", newline="") as fp:
        writer = None
        for kind, size in cases:
            rows = []
            rounds = 12 if size == 190 and kind == "business" else 6
            for n in range(rounds + 1):
                for version, exe in (versions if n % 2 else versions[::-1]):
                    row = dict(kind=kind, size=size, version=version, round=n, **run(exe, kind, size))
                    if writer is None:
                        writer = csv.DictWriter(fp, fieldnames=list(row))
                        writer.writeheader()
                    writer.writerow(row)
                    fp.flush()
                    rows.append(row)
            report(rows)
