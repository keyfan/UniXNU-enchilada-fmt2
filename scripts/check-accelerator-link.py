#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The staged Metal accelerator's link contract must stay pinned and self-consistent.

Why this exists: the accelerator is the one object that binds to classes and addresses this kernel
does not define -- the original IOAcceleratorES base from com.apple.iokit.IOGPUFamily, and the three
imports the audited ABI names. None of that is checked by a compiler here (this host has no IOKit
headers, and the real compile happens in the Linux kernel job), and every one of these facts is
duplicated across four files: the local base-ABI header, the audited ABI JSON, the accelerator
recipe, and the publish entry. A rename or a stray edit on any of them turns into a link error hours
into a CI build, or worse, a class registered against the wrong metaclass.

So this check pins them:
  * drivers/Adreno650/OriginalAcceleratorABI.h is the qualified base: byte-for-byte the AdrenoMetal
    copy (by hash), declares IOAcceleratorES, and asserts both classes are 136 bytes;
  * scripts/data/ioaccelerator-base-abi.json is the pinned audit seed (by hash) and still reports a
    136-byte instance with 168 virtual entries and no operational overrides;
  * the accelerator recipe strips the static initializer out of __mod_init_func and globalizes it,
    and it names the archive the baseline links;
  * the accelerator compiles through the local header, not through ../AdrenoMetal, which the device
    build tree does not carry;
  * the publish entry exists, is gated on its own boot argument, and is called from the board's GPU
    kernel hook, so it is not dead code.
"""
from __future__ import annotations

import hashlib
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers" / "Adreno650"

HEADER = DRIVER / "OriginalAcceleratorABI.h"
HEADER_SHA256 = "2eb54113be34c87f574d278716da09d00aac6211b7542b585510ef2a01d25c05"
ABI_JSON = ROOT / "scripts" / "data" / "ioaccelerator-base-abi.json"
ABI_JSON_SHA256 = "7d898b215006553b4de3820b0a29b4a330ddb5ec44fee77a3695bd6ea682a7be"
ACCELERATOR = DRIVER / "NativeAdrenoAccelerator.cpp"
PUBLISH = DRIVER / "NativeAdrenoMetalPublish.cpp"
RECIPE = ROOT / "scripts" / "build-adreno650-accelerator.py"
ARCHIVE_RECIPE = ROOT / "scripts" / "build-adreno650.py"
HOOKS = ROOT / "package" / "Sdm845KernelHooks.c"

INSTANCE_BYTES = 136
SERVICE_ENTRIES = 168


def sha256(path: Path) -> str:
    """The hash of the file's content, with line endings normalised.

    A checkout on a host with core.autocrlf writes CRLF into the working tree, and the pinned
    hashes are of the repository's own LF content; without this the check would pass on Linux and
    fail on the Windows checkout that edited the files.
    """
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


def main() -> int:
    problems: list[str] = []
    for path in (HEADER, ABI_JSON, ACCELERATOR, PUBLISH, RECIPE, ARCHIVE_RECIPE, HOOKS):
        if not path.is_file():
            problems.append(f"missing {path.relative_to(ROOT)}")
    if problems:
        for problem in problems:
            print("FAIL: " + problem)
        return 1

    header_hash = sha256(HEADER)
    if header_hash != HEADER_SHA256:
        problems.append(f"drivers/Adreno650/OriginalAcceleratorABI.h is {header_hash}, not the qualified "
                        f"{HEADER_SHA256}: it must be the AdrenoMetal copy, unedited")
    header = HEADER.read_text(encoding="utf-8")
    for needle in ("class IOAcceleratorES : public IOService", "OSDeclareAbstractStructors(IOAcceleratorES)",
                   f"sizeof(NATIVE_ACCELERATOR_BASE)=={INSTANCE_BYTES}"):
        if needle not in header:
            problems.append(f"OriginalAcceleratorABI.h no longer declares {needle!r}")

    abi_hash = sha256(ABI_JSON)
    if abi_hash != ABI_JSON_SHA256:
        problems.append(f"scripts/data/ioaccelerator-base-abi.json is {abi_hash}, not the pinned audit "
                        f"{ABI_JSON_SHA256}")
    else:
        plan = json.loads(ABI_JSON.read_text(encoding="utf-8"))
        if plan.get("instance_bytes") != INSTANCE_BYTES:
            problems.append(f"the audited base instance is {plan.get('instance_bytes')}, not {INSTANCE_BYTES}")
        if plan.get("virtual_entries") != SERVICE_ENTRIES:
            problems.append(f"the audited base has {plan.get('virtual_entries')} virtual entries, not {SERVICE_ENTRIES}")
        if plan.get("operational_overrides"):
            problems.append("the audited base reports operational overrides; the staged class would change behaviour")

    recipe = RECIPE.read_text(encoding="utf-8")
    for needle in ("--remove-section=__DATA,__mod_init_func",
                   "--globalize-symbol=__GLOBAL__sub_I_",
                   "libAdreno740Accelerator.late.a",
                   "build/adreno740/libAdreno740.a"):
        if needle not in recipe:
            problems.append(f"build-adreno650-accelerator.py no longer mentions {needle!r}")

    accelerator = ACCELERATOR.read_text(encoding="utf-8")
    if '#include "OriginalAcceleratorABI.h"' not in accelerator:
        problems.append("NativeAdrenoAccelerator.cpp does not include the local OriginalAcceleratorABI.h")
    if "../AdrenoMetal" in accelerator:
        problems.append("NativeAdrenoAccelerator.cpp still reaches into ../AdrenoMetal, which the device tree does not carry")
    for path in DRIVER.glob("*.cpp"):
        if "../AdrenoMetal" in path.read_text(encoding="utf-8", errors="replace"):
            problems.append(f"drivers/Adreno650/{path.name} includes ../AdrenoMetal, which the device tree does not carry")

    if "native_adreno_publish_metal" not in PUBLISH.read_text(encoding="utf-8"):
        problems.append("NativeAdrenoMetalPublish.cpp does not define native_adreno_publish_metal")
    if not re.search(r'PE_parse_boot_argn\s*\(\s*"gpu-metal"', PUBLISH.read_text(encoding="utf-8")):
        problems.append("the publish entry is not gated on its own gpu-metal boot argument")

    hooks = HOOKS.read_text(encoding="utf-8")
    if "native_adreno_publish_metal()" not in hooks:
        problems.append("package/Sdm845KernelHooks.c does not call native_adreno_publish_metal(); the entry would be dead code")
    if 'NativeAdrenoMetalPublish' not in ARCHIVE_RECIPE.read_text(encoding="utf-8"):
        problems.append("build-adreno650.py does not compile NativeAdrenoMetalPublish.cpp")

    if problems:
        for problem in problems:
            print("FAIL: " + problem)
        return 1
    print("ok: the staged accelerator's link contract is pinned -- the qualified 136-byte base header and the "
          "168-entry audited ABI match their hashes, the recipe stages __GLOBAL__sub_I_NativeAdrenoAccelerator.cpp "
          "out of __mod_init_func into build/adreno740/libAdreno740.a, the accelerator includes no ../AdrenoMetal "
          "path, and the publish entry is gated on gpu-metal and called from the board hook")
    return 0


if __name__ == "__main__":
    sys.exit(main())
