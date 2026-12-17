#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The Adreno650 component archive must carry every driver object the service calls.

Why this exists: the archive's source list once omitted six of the service's own helper
translation units (NativeAdrenoBoard, NativeAdrenoSha256, NativeAdrenoFirmware,
NativeAdrenoKernelTime, NativeAdrenoGmuService, NativeAdrenoSmmuService).  The recipe's
symbol audit only runs during the kernel recipe, on Linux, after a multi-hour XNU build, so
the omission survived every local check and only appeared as "NativeAdreno symbols used but
not built here" in the first CI compile that got that far.

The rule is deliberately about membership, not about compiling: this host cannot compile
IOKit sources.  A driver translation unit is either in the archive's list, or it is one of
the documented exclusions below.  A new .cpp that is neither is a decision someone has to
make, not a silent drop.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RECIPE = ROOT / "scripts" / "build-adreno650.py"
DRIVER = ROOT / "drivers" / "Adreno650"

# Driver translation units that are deliberately not in this archive, each with the reason.
EXCLUDED = {
    "NativeAdrenoAccelerator": "the staged accelerator ABI is the board's; scripts/build-adreno650-accelerator.py builds it and appends it to this archive with its original-base stubs",
    "NativeAdrenoClient": "the ABI shim lives behind NativeAdrenoUserClient",
    "NativeAdrenoFirmwareDefaults": "weak image defaults; the board archive carries the strong images",
    "NativeAdrenoGpu": "the legacy single-ring entry; the service drives the ring and CP itself",
    "NativeAdrenoPwrup": "the a7xx power-up list builder; an a630 takes no power-up list",
    "NativeGpuPerfCountersTest": "host test, not a kernel object",
    "NativeGpuTraceTest": "host test, not a kernel object",
}

BOARD_SUPPLIED = (
    "_native_adreno_firmware_image",
    "_native_adreno_firmware_image_size",
    "_native_adreno_sqe_firmware_image",
    "_native_adreno_sqe_firmware_image_size",
)

REQUIRED_HELPERS = (
    "NativeAdrenoBoard",
    "NativeAdrenoSha256",
    "NativeAdrenoFirmware",
    "NativeAdrenoKernelTime",
    "NativeAdrenoGmuService",
    "NativeAdrenoSmmuService",
)


def main() -> int:
    problems: list[str] = []
    if not RECIPE.is_file():
        sys.exit(f"missing {RECIPE}")
    text = RECIPE.read_text(encoding="utf-8")

    listed = set(re.findall(r"'([A-Za-z0-9_]+)'\s*[,)]", text))
    # Only code counts for the "no board source" rule; the recipe's comments name package/Sdm845Gmu.c on purpose.
    code = "\n".join(line.split("#", 1)[0] for line in text.splitlines())
    code = re.sub(r'""".*?"""', "", code, flags=re.S)
    expected = set(EXCLUDED) | set(REQUIRED_HELPERS)
    present = {path.stem for path in DRIVER.glob("*.cpp")}
    for name in sorted(present - listed - set(EXCLUDED)):
        problems.append(f"drivers/Adreno650/{name}.cpp is neither archived nor listed as a documented exclusion")
    for name in sorted(expected - present):
        problems.append(f"{name} is named here but drivers/Adreno650/{name}.cpp does not exist")

    for name in REQUIRED_HELPERS:
        if name not in listed:
            problems.append(f"the archive's source list does not compile {name}.cpp, which the service calls")
    for name in BOARD_SUPPLIED:
        if f"'{name}'" not in text:
            problems.append(f"the symbol audit does not name the board-supplied {name}")
    if not re.search(r"out\s*=\s*ROOT / 'build/adreno740'", code) or "archive = out / 'libAdreno740.a'" not in code:
        problems.append("the archive path is not build/adreno740/libAdreno740.a, which the baseline links")
    if re.search(r"package/Sdm845[A-Za-z0-9_]*\.c", code):
        problems.append("the component archive compiles a package/Sdm845 source; the board archive owns those")

    if problems:
        for problem in problems:
            print("FAIL: " + problem)
        return 1
    print("ok: the Adreno650 archive compiles its service, the six helpers it calls and every other driver "
          "translation unit that is not an explicit, reasoned exclusion, takes the four firmware globals from the "
          "board archive, keeps build/adreno740/libAdreno740.a and carries no package/Sdm845 source")
    return 0


if __name__ == "__main__":
    sys.exit(main())
