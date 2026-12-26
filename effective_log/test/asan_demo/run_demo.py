#!/usr/bin/env python3
"""Run the expected ASan failure and its ownership fix; preserve real evidence."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def command_text(argv):
    if os.name == "nt":
        return subprocess.list2cmdline(argv)
    import shlex
    return " ".join(shlex.quote(arg) for arg in argv)


def record_command(name, argv, report_dir, env, timeout):
    command = [str(arg) for arg in argv]
    completed = subprocess.run(command, cwd=str(ROOT), env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               timeout=timeout)
    stdout = completed.stdout.decode("utf-8", errors="replace")
    stderr = completed.stderr.decode("utf-8", errors="replace")
    (report_dir / (name + ".stdout.txt")).write_text(stdout, encoding="utf-8")
    (report_dir / (name + ".stderr.txt")).write_text(stderr, encoding="utf-8")
    item = {"command": command, "command_text": command_text(command),
            "returncode": completed.returncode}
    (report_dir / (name + ".json")).write_text(
        json.dumps(item, indent=2, ensure_ascii=False), encoding="utf-8")
    return item, stdout, stderr


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=shutil.which("clang++") or shutil.which("g++"))
    parser.add_argument("--report-root", type=Path, default=HERE / "results")
    parser.add_argument("--timeout", type=int, default=30)
    args = parser.parse_args()
    if not args.cxx:
        parser.error("No C++ compiler found; pass --cxx /path/to/clang++ or g++")
    compiler = Path(shutil.which(args.cxx) or args.cxx).resolve()
    if not compiler.is_file():
        parser.error("Compiler does not exist: " + str(compiler))

    run_id = datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + "-" + str(os.getpid())
    report_dir = args.report_root.resolve() / run_id
    report_dir.mkdir(parents=True, exist_ok=False)
    build_dir = ROOT / "build-asan-demo" / run_id
    build_dir.mkdir(parents=True, exist_ok=False)
    binary = build_dir / ("asan_async_lifetime_demo.exe" if os.name == "nt"
                          else "asan_async_lifetime_demo")
    temp_dir = build_dir / "tmp"
    temp_dir.mkdir()
    env = os.environ.copy()
    # Keep compiler intermediates inside this run's writable build directory.
    for name in ("TMP", "TEMP", "TMPDIR"):
        env[name] = str(temp_dir)
    env["PATH"] = str(compiler.parent) + os.pathsep + env.get("PATH", "")
    # This run checks lifetime errors only; it is not a leak-detection run.
    env["ASAN_OPTIONS"] = "halt_on_error=1:abort_on_error=0:exitcode=86:detect_leaks=0"
    symbolizer = compiler.parent / ("llvm-symbolizer.exe" if os.name == "nt"
                                    else "llvm-symbolizer")
    if symbolizer.is_file():
        env["ASAN_SYMBOLIZER_PATH"] = str(symbolizer)
    sources = [HERE / "asan_async_lifetime_demo.cpp",
               ROOT / "context" / "thread_pool.cpp",
               ROOT / "context" / "thread_pool.h"]
    snapshots = report_dir / "source_snapshot"
    snapshots.mkdir()
    hashes = {}
    for source in sources:
        relative = source.relative_to(ROOT)
        dest = snapshots / relative
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(str(source), str(dest))
        hashes[str(relative)] = digest(source)
    shutil.copyfile(str(Path(__file__)), str(report_dir / "run_demo.snapshot.py"))
    metadata = {"run_id": run_id, "platform": platform.platform(),
                "machine": platform.machine(), "python": sys.version,
                "compiler": str(compiler), "source_sha256": hashes,
                "build_temp_dir": str(temp_dir),
                "ASAN_OPTIONS": env["ASAN_OPTIONS"], "commands": [],
                "scope": "Isolated async payload lifetime example using project MthreadPool; not a full logger test",
                "status": "FAIL"}
    failure = None
    try:
        version, version_out, _ = record_command(
            "compiler-version", [compiler, "--version"], report_dir, env, args.timeout)
        metadata["commands"].append(version)
        if version["returncode"] != 0:
            raise RuntimeError("Compiler version command failed")
        if "clang" in version_out.lower():
            resource, resource_out, _ = record_command(
                "compiler-resource-dir", [compiler, "-print-resource-dir"],
                report_dir, env, args.timeout)
            metadata["commands"].append(resource)
            if resource["returncode"] == 0 and os.name == "nt":
                runtime_dir = Path(resource_out.strip()) / "lib" / "windows"
                env["PATH"] = str(runtime_dir) + os.pathsep + env["PATH"]
                metadata["asan_runtime_dir"] = str(runtime_dir)
        if symbolizer.is_file():
            metadata["ASAN_SYMBOLIZER_PATH"] = str(symbolizer)
        compile_argv = [compiler, "-std=c++17", "-g", "-O1",
                        "-fno-omit-frame-pointer", "-fno-optimize-sibling-calls",
                        "-fsanitize=address", "-pthread", "-I", ROOT,
                        sources[0], sources[1], "-o", binary]
        build, _, _ = record_command("build", compile_argv, report_dir, env, args.timeout)
        metadata["commands"].append(build)
        if build["returncode"] != 0:
            raise RuntimeError("Build failed; see build.stderr.txt")
        metadata["binary_sha256"] = digest(binary)
        fixed, fixed_out, fixed_err = record_command(
            "fixed", [binary, "--fixed"], report_dir, env, args.timeout)
        metadata["commands"].append(fixed)
        if (fixed["returncode"] != 0 or "FIXED PASS: payload checksum=4864" not in fixed_out
                or "ERROR: AddressSanitizer" in fixed_err):
            raise RuntimeError("Fixed mode did not pass; inspect fixed output")
        bug, bug_out, bug_err = record_command(
            "bug", [binary, "--bug"], report_dir, env, args.timeout)
        metadata["commands"].append(bug)
        detected = "ERROR: AddressSanitizer: heap-use-after-free" in bug_err
        metadata["expected_error_detected"] = detected
        metadata["fixed_returncode"] = fixed["returncode"]
        metadata["bug_returncode"] = bug["returncode"]
        if bug["returncode"] == 0 or not detected:
            raise RuntimeError("Bug mode did not produce the expected ASan diagnostic")
        metadata["status"] = "PASS"
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        failure = str(error)
        metadata["failure"] = failure
    (report_dir / "result.json").write_text(
        json.dumps(metadata, indent=2, ensure_ascii=False), encoding="utf-8")
    lines = ["# ASan async lifetime demonstration", "",
             "- Status: " + metadata["status"],
             "- Platform: " + metadata["platform"],
             "- Compiler: `" + str(compiler) + "`",
             "- Scope: " + metadata["scope"],
             "- ASAN_OPTIONS: `" + env["ASAN_OPTIONS"] + "`", "",
             "PASS means the deliberately unsafe mode was rejected and the ownership fix passed.",
             "It does not mean the entire logger was tested or is free of memory errors.", "",
             "## Scenario", "",
             "The producer allocates a 64-byte log payload. A project MthreadPool worker waits on a gate.",
             "In --bug, the producer frees the payload before opening the gate; the worker reads a dangling pointer.",
             "In --fixed, the task captures shared ownership and keeps the payload alive through the read.", "",
             "## Actual commands and exits", ""]
    for item in metadata["commands"]:
        lines.extend(["```text", item["command_text"], "```",
                      "Exit code: " + str(item["returncode"]), ""])
    if failure:
        lines.extend(["## Failure", "", failure, ""])
    lines.extend(["## Evidence", "",
                  "- [Unsafe run: ASan stderr](bug.stderr.txt)",
                  "- [Fixed run: stdout](fixed.stdout.txt)",
                  "- [Fixed run: stderr](fixed.stderr.txt)",
                  "- [Build diagnostics](build.stderr.txt)",
                  "- [Machine-readable result and source hashes](result.json)",
                  "- Matching inputs are preserved under source_snapshot/.",
                  "- Leak detection was disabled for this experiment.", ""])
    (report_dir / "REPORT.md").write_text("\n".join(lines), encoding="utf-8")
    print(metadata["status"] + ": " + str(report_dir / "REPORT.md"))
    return 0 if metadata["status"] == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
