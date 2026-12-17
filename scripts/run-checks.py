#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Run every repository check from one table.

The checks in ``scripts/`` are the contract between the board description and the
code that programs it: each one exists because a number, a blob or a symbol is
written down twice and nothing else compares the two copies.  They used to be run
by a scratch script that lived outside the repository while the workflow listed
them again, by hand, in YAML -- two lists that had already drifted (the local one
ran ``check-selected-config.py`` without ``--require-config``, the workflow ran it
with).  This file is the single list.  The workflow calls it in two stages so the
pre-network checks still run before the slow steps, and ``--verify-workflow``
fails if the YAML ever spells a checker out by hand again.

Stages, in the order a run needs them:

  pre    checks that need only this repository and the SoC layer
  post   checks that need the assembled ``.config``, so they run after
         ``unixnu defconfig``; ``--require-config`` turns a missing file from a
         note into a failure, which is what CI wants
  local  checks that need the framework checkout (``--framework``): the porting
         record and ``unixnu status``

Usage:
  python scripts/run-checks.py --soc ../UniXNU-sdm845-common
  python scripts/run-checks.py --soc ../UniXNU-sdm845-common --stage pre
  python scripts/run-checks.py --soc ../UniXNU-sdm845-common --require-config --stage post
  python scripts/run-checks.py --framework ../UniXNU-fmt2 --soc ../UniXNU-sdm845-common
  python scripts/run-checks.py --verify-workflow

Each check prints one line, ``<label>: exit=<n> <last line of its output>``,
followed by ``all-checks True`` or ``all-checks False``.  The exit status is 0
only when every scheduled check passed.
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
WORKFLOW = ROOT / ".github" / "workflows" / "format2.yml"

# label, script, extra arguments, stages it belongs to, needs the SoC path
CHECKS = [
    ("manifests", "check-manifests.py", [], ("pre",), True),
    ("dts-structure", "check-dts-structure.py", [], ("pre",), False),
    ("opp-check", "check-opp-tables.py", [], ("pre",), True),
    ("phandle-check", "check-dts-phandles.py", [], ("pre",), True),
    ("clock-cells", "check-clock-cells.py", [], ("pre",), True),
    ("iommu-cells", "check-iommu-cells.py", [], ("pre",), True),
    ("gmu-smmu", "check-gmu-smmu.py", [], ("pre",), False),
    ("cp-sqe-enable", "check-cp-sqe-enable.py", [], ("pre",), False),
    ("gpu-boot-args", "check-gpu-boot-args.py", [], ("pre",), False),
    ("interrupt-cells", "check-interrupts.py", [], ("pre",), True),
    ("cpus", "check-cpus.py", [], ("pre",), False),
    ("regulators", "check-regulators.py", [], ("pre",), True),
    ("display-rsc", "check-display-rsc.py", [], ("pre",), True),
    ("display-opps", "check-display-opps.py", [], ("pre",), True),
    ("rsc-vote", "check-rsc-vote.py", [], ("pre",), True),
    ("rpmpd-vote", "check-rpmpd-vote.py", [], ("pre",), True),
    ("cmddb", "check-cmddb.py", [], ("pre",), True),
    ("corner-vote", "check-corner-vote.py", [], ("pre",), True),
    ("publishing", "check-publishing.py", [], ("pre",), True),
    ("ufs", "check-ufs.py", [], ("pre",), True),
    ("ufs-host", "check-ufs-host.py", [], ("pre",), True),
    ("ufs-power", "check-ufs-power.py", [], ("pre",), False),
    ("porting", "check-porting.py", [], ("pre",), True),
    ("board-memory", "check-board-memory.py", [], ("pre",), False),
    ("archives-linked", "check-archives-linked.py", [], ("pre",), False),
    ("dsi-blobs", "check-dsi-command-blobs.py", [], ("pre",), False),
    ("gmu-firmware", "check-gmu-firmware.py", [], ("pre",), False),
    ("sqe-firmware", "check-sqe-firmware.py", [], ("pre",), False),
    ("gmu-pdc-writes", "check-gmu-pdc-writes.py", [], ("pre",), False),
    ("gmu-fal-writes", "check-gmu-fal-writes.py", [], ("pre",), False),
    ("gmu-dcvs-writes", "check-gmu-dcvs-writes.py", [], ("pre",), False),
    ("gmu-bw-table", "check-gmu-bw-table.py", [], ("pre",), False),
    ("gmu-hfi-v1", "check-gmu-hfi-v1.py", [], ("pre",), False),
    ("driver-symbols", "check-driver-symbols.py", [], ("pre",), False),
    ("adreno-archive", "check-adreno-archive.py", [], ("pre",), False),
    ("accelerator-link", "check-accelerator-link.py", [], ("pre",), False),
    ("device-baseline", "check-device-baseline.py", [], ("pre",), False),
    ("device-iomem", "check-device-iomem.py", [], ("pre",), False),
    ("tree-layout", "check-tree-layout.py", [], ("pre",), False),
    ("board-archive", "check-board-archive.py", [], ("pre",), False),
    ("archives-plan", "check-archives-plan.py", [], ("pre",), False),
    ("kernel-hooks", "check-kernel-hooks.py", [], ("pre",), False),
    ("build-toolchain", "check-build-toolchain.py", [], ("pre",), False),
    ("prelink-kernel", "check-prelink-kernel.py", [], ("pre",), False),
    ("kernel-image", "check-kernel-image.py", [], ("pre",), False),
    ("image-job", "check-image-job.py", [], ("pre", "image"), False),
    ("firmware-modules", "check-firmware-modules.py", [], ("pre", "image"), False),
    ("boot-dtb", "check-boot-dtb.py", [], ("pre", "image"), False),
    ("boot-images", "check-boot-images.py", ["--selftest"], ("pre",), False),
    ("flash-plan", "check-flash-plan.py", [], ("pre",), False),
    ("kext-matching", "check-kext-matching.py", [], ("pre",), False),
    ("gpu-boot", "check-gpu-boot.py", [], ("pre",), False),
    ("gpu-start", "check-gpu-start.py", [], ("pre",), False),
    ("kernel-closures", "check-kernel-closures.py", [], ("pre",), False),
    ("patch-series", "check-patch-series.py", [], ("pre",), False),
    ("gmu-abi-shim", "check-gmu-abi-shim.py", [], ("pre",), False),
    ("gmu-clock-order", "check-gmu-clock-order.py", [], ("pre",), True),
    ("gmu-power-on", "check-gmu-power-on.py", [], ("pre",), False),
    ("gmu-timestamp", "check-gmu-timestamp.py", [], ("pre",), False),
    ("gpu-context-join", "check-gpu-context-join.py", [], ("pre",), True),
    ("irq-mask-generation", "check-irq-mask-generation.py", [], ("pre",), False),
    ("ring-no-update", "check-ring-no-update.py", [], ("pre",), False),
    ("gpu-windows", "check-gpu-windows.py", [], ("pre",), True),
    ("hfi-wire", "check-hfi-wire.py", [], ("pre",), False),
    ("gmu-hfi-budget", "check-gmu-hfi-budget.py", [], ("pre",), False),
    ("gmu-start-sequence", "check-gmu-start-sequence.py", [], ("pre",), False),
    ("gmu-fault-report", "check-gmu-fault-report.py", [], ("pre",), False),
    ("gmu-smmu-table", "check-gmu-smmu-table.py", [], ("pre",), False),
    ("adt-contract", "check-adt-contract.py", [], ("pre",), False),
    ("boot-args", "check-boot-args.py", [], ("pre",), False),
    ("kernel-args", "check-kernel-args.py", [], ("pre",), False),
    ("payload-args", "check-payload-args.py", [], ("pre",), False),
    ("early-boot-patches", "check-early-boot-patches.py", [], ("pre",), False),
    ("bootstrap-pool", "check-bootstrap-pool.py", [], ("pre",), False),
    ("probe-knobs", "check-probe-knobs.py", [], ("pre",), False),
    ("probe-installed", "check-probe-installed.py", ["--selftest"], ("pre",), False),
    ("adt-topology", "check-adt-topology.py", [], ("pre",), False),
    ("panic-log", "check-panic-log.py", [], ("pre",), False),
    ("panic-reset", "check-panic-reset.py", [], ("pre",), False),
    ("status-pin", "check-status-pin.py", [], ("pre",), False),
    ("config", "check-selected-config.py", [], ("post",), True),
]

# Checks that live in the framework checkout rather than here.
FRAMEWORK_CHECKS = [
    ("porting-record", ["scripts/porting-record.py", "check"], (), None),
    # A status line that says the tree is not reproducible is a failure even when the
    # command exits 0: the message is the finding, and a check that ignores it lets the
    # one real drift it could report pass unseen.
    ("unixnu-status", ["unixnu", "status"], (), "not reproducible"),
]

STAGES = ("pre", "post", "local", "image")
SCRIPT_PATTERN = re.compile(r"scripts/([\w.-]+\.py)")


def out(message):
    print(message)


def run(label, argv, cwd, env, note="", forbid=None):
    """Run one check and print its one-line report.  True when it exited 0
    and its output does not contain the forbidden phrase."""
    proc = subprocess.run(argv, cwd=cwd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", env=env)
    lines = (proc.stdout.strip().splitlines() or [""])
    tail = lines[-1][:160] if lines else ""
    out(f"{label}: exit={proc.returncode} {tail}".rstrip())
    for line in proc.stderr.strip().splitlines()[-1:]:
        out(f"   stderr: {line[:160]}")
    if forbid and forbid in proc.stdout:
        out(f"   {label}: the output still says {forbid!r}")
        return False
    if proc.returncode != 0 and note:
        out(f"   {note}")
    return proc.returncode == 0


def environment(device):
    env = dict(os.environ)
    env["PYTHONIOENCODING"] = "utf-8"
    # The sandboxed Windows harness denies the system temp directory, and the
    # checkers that shell out (unixnu -> git) inherit whatever TMP says.
    scratch = device.parent / "tmp"
    if scratch.is_dir():
        env.setdefault("TMP", str(scratch))
        env.setdefault("TEMP", str(scratch))
    return env


def select(stages, soc):
    """Return the scheduled (label, argv-args, needs_soc) rows for these stages."""
    rows = []
    for label, script, extra, wanted, needs_soc in CHECKS:
        if not set(wanted) & set(stages):
            continue
        if needs_soc and not soc:
            out(f"{label}: skipped (no --soc)")
            continue
        rows.append((label, ["scripts/" + script, *extra], needs_soc))
    return rows


def run_table(stages, device, soc, framework, require_config, env):
    ok = True
    for label, args, needs_soc in select(stages, soc):
        argv = [sys.executable, *args]
        if needs_soc:
            argv += ["--soc", str(soc)]
        if label == "config" and require_config:
            argv.append("--require-config")
        ok &= run(label, argv, device, env)

    if "local" in stages:
        if not framework:
            out("porting-record: skipped (no --framework)")
            out("unixnu-status: skipped (no --framework)")
            return ok
        for label, args, _, forbid in FRAMEWORK_CHECKS:
            if label == "porting-record":
                argv = [sys.executable, str(framework / args[0]), args[1],
                        "--device", str(device)]
            else:
                argv = [sys.executable, str(framework / args[0]), args[1],
                        "-D", str(device)]
            ok &= run(label, argv, framework, env, forbid=forbid)
    return ok


def workflow_invocations():
    """Every `python scripts/<name>.py ...` line the workflow spells out itself."""
    if not WORKFLOW.is_file():
        return None
    text = WORKFLOW.read_text(encoding="utf-8")
    found = []
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped.startswith("python "):
            continue
        match = SCRIPT_PATTERN.search(stripped)
        if match:
            found.append((match.group(1), stripped))
    return found


def verify_workflow(quiet):
    """Fail when the workflow names a checker instead of calling this file.

    Generators are allowed to appear: the generated C has to exist before the host
    tests compile, so the build step runs ``gen-gmu-firmware.py`` and the
    ``gmu-firmware`` check then proves the output.  Checkers are not: a step that
    calls a checker directly is the drift this file exists to stop.
    """
    text = WORKFLOW.read_text(encoding="utf-8") if WORKFLOW.is_file() else None
    if text is None:
        out(f"FAIL {WORKFLOW} does not exist")
        return 1

    problems = []
    for script, line in workflow_invocations():
        if script.startswith("gen-") or script == "run-checks.py":
            continue
        problems.append(f"{script} is spelled out in the workflow: {line}")
    if not re.search(r"python [^\n]*run-checks\.py", text):
        problems.append("the workflow never calls scripts/run-checks.py")

    # The post stage reads the assembled .config, so it has to be scheduled after
    # `unixnu defconfig` writes the file, and the pre stage before the network work.
    # Match command lines, not prose: the step comments name both commands too.
    defconfig = re.search(r"python [^\n]*unixnu defconfig", text)
    pre = re.search(r"python [^\n]*run-checks\.py[^\n]*--stage pre", text)
    post = re.search(r"python [^\n]*run-checks\.py[^\n]*--stage post", text)
    if not pre:
        problems.append("the workflow never schedules the pre stage")
    if not post:
        problems.append("the workflow never schedules the post stage")
    if not defconfig:
        problems.append("the workflow never runs unixnu defconfig")
    elif pre and pre.start() > defconfig.start():
        problems.append("the pre stage is scheduled after unixnu defconfig")
    elif post and post.start() < defconfig.start():
        problems.append("the post stage is scheduled before unixnu defconfig")

    for problem in problems:
        out(f"FAIL {problem}")
    if problems:
        return 1
    if not quiet:
        out(f"ok: the workflow hands every check to scripts/run-checks.py "
            f"(pre before unixnu defconfig, post after it, {len(CHECKS)} checks in the "
            f"table, only generators spelled out by hand)")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--device", default=str(ROOT),
                        help="device repository root (default: this file's parent)")
    parser.add_argument("--soc", help="SDM845 SoC layer checkout, needed by four checks")
    parser.add_argument("--framework", help="UniXNU fork checkout, needed by the local stage")
    parser.add_argument("--stage", action="append", choices=STAGES,
                        help="run only these stages (repeatable; default: every usable one)")
    parser.add_argument("--require-config", action="store_true",
                        help="treat a missing assembled .config as a failure")
    parser.add_argument("--list", action="store_true", help="print the table and exit")
    parser.add_argument("--verify-workflow", action="store_true",
                        help="check the CI workflow does not spell checks out by hand")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    if args.list:
        for label, script, _extra, stages, needs_soc in CHECKS:
            out(f"{label:16s} scripts/{script:28s} {','.join(stages)}"
                f"{' soc' if needs_soc else ''}")
        for label, args, _ in FRAMEWORK_CHECKS:
            out(f"{label:16s} framework/{args[0]:19s} local")
        return 0

    if args.verify_workflow:
        return verify_workflow(args.quiet)

    device = pathlib.Path(args.device).resolve()
    soc = pathlib.Path(args.soc).resolve() if args.soc else None
    framework = pathlib.Path(args.framework).resolve() if args.framework else None
    stages = args.stage or list(STAGES)

    ok = run_table(stages, device, soc, framework, args.require_config, environment(device))
    out(f"all-checks {ok}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())