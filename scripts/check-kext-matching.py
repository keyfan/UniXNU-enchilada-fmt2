#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold the Adreno kext's personalities, the device tree and the C guards together.

A kext personality is the only way an IOService is ever offered a platform
node: IOKit builds a matching dictionary from the plist entry and asks each
candidate nub whether it compares equal to IONameMatch. Three things have to
agree for the GPU chain to attach:

  * every personality names the node it wants, with strings the node actually
    carries in its "compatible" property (dts/sdm845.dtsi);
  * no two personalities name the same string, or one of the three services
    would shadow another;
  * the C guard in the service (`advertisesAdreno`, `advertisesGmu`,
    `advertisesSmmu`) accepts exactly the same names, and compares whole
    strings -- a prefix scan accepts "qcom,adreno-gmu-630.2" as "qcom,adreno".

The plist is also checked for being reachable: a built-in kext's personalities
only reach IOKit through the __PRELINK_INFO:__kmod_info table, so the file has
to be named somewhere that builds that table. This port builds with
--skip-prelink, so the plist is documentation for now and the board's entry
point is package/Sdm845GpuProbe.h; the record says so and the checker refuses
to let that sentence disappear without the plist becoming embedded.

Exit code 0 on success, 1 with one line per problem otherwise.
"""

from __future__ import annotations

import pathlib
import plistlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers" / "Adreno650"
DT = ROOT.parent / "UniXNU-sdm845-common" / "dts" / "sdm845.dtsi"
PLIST = DRIVER / "Info.plist"
MIGRATION = ROOT / "MIGRATION.md"

# personality name -> (IOClass, dts label, compatible strings in order)
EXPECTED = {
    "enchilada a630 Adreno": ("NativeAdrenoGpuService", "gpu",
                              ["qcom,adreno-630.2", "qcom,adreno"]),
    "enchilada a630 Adreno SMMU": ("NativeAdrenoSmmuService", "adreno_smmu",
                                   ["qcom,sdm845-smmu-v2", "qcom,adreno-smmu"]),
    "enchilada a630 Adreno GMU": ("NativeAdrenoGmuService", "gmu",
                                  ["qcom,adreno-gmu-630.2", "qcom,adreno-gmu"]),
}

# service file -> (guard function, the strings it must accept)
GUARDS = {
    "NativeAdrenoService.cpp": ("advertisesAdreno", ["qcom,adreno-630.2", "qcom,adreno"]),
    "NativeAdrenoGmuService.cpp": ("advertisesGmu", ["qcom,adreno-gmu-630.2", "qcom,adreno-gmu"]),
    "NativeAdrenoSmmuService.cpp": ("advertisesSmmu", ["qcom,sdm845-smmu-v2", "qcom,adreno-smmu"]),
}


def mask(text: str) -> str:
    """Blank comments and string literals, preserving offsets."""
    out = list(text)
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            out[i] = out[i + 1] = " "
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] != "\n":
                    out[i] = " "
                i += 1
            if i + 1 < n:
                out[i] = out[i + 1] = " "
                i += 2
        elif c == '"':
            out[i] = " "
            i += 1
            while i < n and text[i] != '"':
                out[i] = " "
                i += 1
            if i < n:
                out[i] = " "
                i += 1
        else:
            i += 1
    return "".join(out)


def node_body(text: str, label: str) -> str:
    match = re.search(r"\b%s:\s*[\w,-]+@[0-9a-fA-F]+\s*\{" % re.escape(label), mask(text))
    if not match:
        raise SystemExit("dts: node %s not found" % label)
    depth = 0
    for i in range(match.end() - 1, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[match.end():i]
    raise SystemExit("dts: node %s is not closed" % label)


def compatible_list(body: str) -> list[str]:
    match = re.search(r"compatible\s*=\s*(.+?);", body, re.S)
    if not match:
        return []
    return re.findall(r'"([^"]+)"', match.group(1))


def check_plist(problems):
    with PLIST.open("rb") as handle:
        try:
            document = plistlib.load(handle)
        except Exception as error:  # noqa: BLE001 - report the parse failure
            problems.append("Info.plist does not parse: %s" % error)
            return
    if document.get("CFBundlePackageType") != "KEXT":
        problems.append('Info.plist: CFBundlePackageType is not "KEXT"')
    if document.get("CFBundleIdentifier") != "org.blu-sharky.NativeAdreno":
        problems.append("Info.plist: CFBundleIdentifier changed")
    personalities = document.get("IOKitPersonalities") or {}
    if set(personalities) != set(EXPECTED):
        problems.append("Info.plist: personalities are %s, expected %s"
                        % (sorted(personalities), sorted(EXPECTED)))
    claimed: dict[str, str] = {}
    for name, (klass, label, names) in EXPECTED.items():
        entry = personalities.get(name)
        if not isinstance(entry, dict):
            continue
        if entry.get("IOClass") != klass:
            problems.append("Info.plist: %s has IOClass %r, expected %r"
                            % (name, entry.get("IOClass"), klass))
        if entry.get("IOProviderClass") != "IOPlatformDevice":
            problems.append("Info.plist: %s does not match IOPlatformDevice" % name)
        score = entry.get("IOProbeScore")
        if not isinstance(score, int) or score <= 0:
            problems.append("Info.plist: %s has no positive IOProbeScore" % name)
        match = entry.get("IONameMatch")
        if not isinstance(match, list) or not match:
            problems.append("Info.plist: %s has no IONameMatch, so it would match "
                            "every IOPlatformDevice at its score" % name)
            continue
        if match != names:
            problems.append("Info.plist: %s matches %r, expected %r"
                            % (name, match, names))
        body = node_body(DT.read_text(encoding="utf-8"), label)
        available = compatible_list(body)
        missing = [item for item in match if item not in available]
        if missing:
            problems.append("Info.plist: %s matches %s, which %s does not declare "
                            "(it declares %s)" % (name, missing, label, available))
        for item in match:
            if item in claimed and claimed[item] != name:
                problems.append("Info.plist: %s and %s both match %r"
                                % (claimed[item], name, item))
            claimed[item] = name


def check_guards(problems):
    helper = (DRIVER / "NativeAdrenoCompatible.h").read_text(encoding="utf-8")
    if "strnlen(text+at,length-at)" not in helper or "memcmp(text+at,wanted,span)" not in helper:
        problems.append("NativeAdrenoCompatible.h no longer walks the NUL-separated "
                        "compatible list as whole strings")
    if "needle" in helper:
        problems.append("NativeAdrenoCompatible.h compares prefixes again")
    for filename, (guard, names) in GUARDS.items():
        text = (DRIVER / filename).read_text(encoding="utf-8")
        masked = mask(text)
        match = re.search(r"static bool %s\(IOService \*provider\)\s*\{" % guard, masked)
        if not match:
            problems.append("%s: %s is missing" % (filename, guard))
            continue
        depth = 0
        start = match.end() - 1
        for i in range(start, len(masked)):
            if masked[i] == "{":
                depth += 1
            elif masked[i] == "}":
                depth -= 1
                if depth == 0:
                    body = text[start:i + 1]
                    break
        else:
            problems.append("%s: %s is not closed" % (filename, guard))
            continue
        called = re.findall(r'adrenoCompatibleIs\(provider,"([^"]+)"\)', body)
        if called != names:
            problems.append("%s: %s accepts %r, expected %r"
                            % (filename, guard, called, names))
        if "needle" in text:
            problems.append("%s: still scans for a prefix instead of a name" % filename)
        if '#include "NativeAdrenoCompatible.h"' not in text:
            problems.append("%s: does not include NativeAdrenoCompatible.h" % filename)


def check_record(problems):
    text = MIGRATION.read_text(encoding="utf-8")
    flat = re.sub(r"\s+", " ", text)
    if "--skip-prelink" not in flat:
        problems.append("MIGRATION.md no longer records that the kernel is built "
                        "without prelink, which is why the personalities are inert")
    if "Sdm845GpuProbe.h" not in text:
        problems.append("MIGRATION.md no longer names package/Sdm845GpuProbe.h as the "
                        "board entry point for the GPU chain")
    if "never published" not in flat and "not published" not in flat:
        problems.append("MIGRATION.md no longer records that the plist personalities "
                        "are not published by a native-only kernel")


def main() -> int:
    problems: list[str] = []
    check_plist(problems)
    check_guards(problems)
    check_record(problems)
    for problem in problems:
        print("FAIL: %s" % problem)
    if problems:
        return 1
    print("ok: the three Adreno personalities name the three device-tree nodes "
          "exactly (gpu qcom,adreno-630.2, adreno_smmu qcom,sdm845-smmu-v2, "
          "gmu qcom,adreno-gmu-630.2), no name is claimed twice, each C guard "
          "accepts the same names as whole strings, and the record says the "
          "native-only kernel never publishes them")
    return 0


if __name__ == "__main__":
    sys.exit(main())
