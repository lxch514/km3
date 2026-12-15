#!/usr/bin/env python3
"""Read-only provenance/export/case preservation check; no compilation or hardware."""
import hashlib
import json
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[7]
EVIDENCE = Path(__file__).resolve().parent
MANIFEST = json.loads((EVIDENCE / "installed-source-manifest.json").read_text())

def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)

paths = [row["path"] for row in MANIFEST["files"]]
assert not git("diff", MANIFEST["merge_base"], MANIFEST["integration_head"], "--", *paths)
print("three_way_base_preservation: PASS (12 owned paths unchanged at integration HEAD)")
for row in MANIFEST["files"]:
    data = (ROOT / row["path"]).read_bytes()
    expected = git("show", MANIFEST["source_commit"] + ":" + row["path"])
    assert data == expected, row["path"]
    assert hashlib.sha256(data).hexdigest() == row["sha256"], row["path"]
print("installed_source_exact_bytes: PASS (12/12)")
runtime = "device/tools/lift_bench/multi_runtime.cpp"
old = git("show", MANIFEST["integration_head"] + ":" + runtime).decode()
new = (ROOT / runtime).read_text()
exports = re.compile(r"^(?:void\*|uint32_t|int)\s+(km3_lift_\w+)\s*\(", re.M)
old_exports, new_exports = set(exports.findall(old)), set(exports.findall(new))
assert old_exports <= new_exports, sorted(old_exports - new_exports)
print(f"preexisting_runtime_export_definitions: PASS ({len(old_exports)}/{len(old_exports)})")
print("additive_runtime_exports: " + ", ".join(sorted(new_exports - old_exports)))
case_pattern = re.compile(r"^KM3_TEST\((\w+)\)", re.M)
for path in paths:
    if "/tests/" not in path:
        continue
    old_cases = set(case_pattern.findall(git("show", MANIFEST["integration_head"] + ":" + path).decode()))
    new_cases = set(case_pattern.findall((ROOT / path).read_text()))
    assert old_cases <= new_cases, path
    print(f"test_cases_preserved: {path}: {len(old_cases)} existing; {len(new_cases-old_cases)} installed cases added; {len(new_cases)} total")
    for case in sorted(new_cases - old_cases):
        print("  + " + case)
subprocess.run(["git", "diff", "--check", "--", *paths], cwd=ROOT, check=True)
print("git_diff_check: PASS")
print("compilation_or_runtime_tests: NOT RUN (build-owner scheduling required)")
