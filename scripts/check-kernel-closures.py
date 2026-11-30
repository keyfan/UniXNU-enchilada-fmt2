#!/usr/bin/env python3
"""Tie every kernel feature the defconfig asks for to the build script's closure guard.

`build-xnu-4k-baseline.sh` refuses several combinations before it compiles a line, and the
defconfig used to be able to promise a feature whose closure this board does not have. A
six-hour CI run is an expensive way to learn that, so the same rules are checked here, with
the script's own error strings pinned so a rule cannot outlive the guard it mirrors.
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
DEFAULT_FRAMEWORK = ROOT.parent / "UniXNU-fmt2"
CONFIG = ROOT / "configs" / "enchilada_defconfig"


def baseline_path(framework: pathlib.Path) -> pathlib.Path:
    for candidate in (ROOT / "scripts" / "build-xnu-4k-baseline.sh",
                      framework / "scripts" / "build-xnu-4k-baseline.sh"):
        if candidate.exists():
            return candidate
    raise SystemExit("build-xnu-4k-baseline.sh not found: %s" % framework)


def mask_comments(text: str) -> str:
    out = list(text)
    i = 0
    while i < len(out):
        if out[i] == "#":
            while i < len(out) and out[i] != "\n":
                out[i] = " "
                i += 1
        else:
            i += 1
    return "".join(out)


class Config:
    def __init__(self, text: str) -> None:
        self.values: dict[str, str] = {}
        for name, value in re.findall(r"^(CONFIG_XNU_[A-Z0-9_]+)=(.*)$", mask_comments(text), re.M):
            self.values[name] = value.strip()

    def flag(self, name: str) -> bool:
        return self.values.get(name) == "y"

    def text(self, name: str, default: str = "") -> str:
        raw = self.values.get(name, default)
        if len(raw) >= 2 and raw[0] == raw[-1] == '"':
            return raw[1:-1]
        return raw


# (rule id, description, the exact guard message in the script, predicate)
RULES = (
    ("ram-block",
     "CONFIG_XNU_NATIVE_RAM_BLOCK",
     "NativeRamBlock requires the qualified original storage/AES prelink closure",
     lambda c: c.flag("CONFIG_XNU_NATIVE_RAM_BLOCK")
     and not c.flag("CONFIG_XNU_SOURCE_STORAGE")
     and not c.flag("CONFIG_XNU_NATIVE_AES")),
    ("native-aes",
     "CONFIG_XNU_NATIVE_AES",
     "NativeAES currently requires the qualified original AES/crypto prelink closure",
     lambda c: c.flag("CONFIG_XNU_NATIVE_AES")
     and (c.text("CONFIG_XNU_CRYPTO_BOOTSTRAP", "source") != "prelinked"
          or not c.flag("CONFIG_XNU_SOURCE_CORECRYPTO14"))),
    ("virtio-block",
     "CONFIG_XNU_NATIVE_VIRTIO_BLOCK",
     "NativeVirtioBlock currently requires the qualified NativeAES/original-storage prelink baseline",
     lambda c: c.flag("CONFIG_XNU_NATIVE_VIRTIO_BLOCK") and not c.flag("CONFIG_XNU_NATIVE_AES")),
    ("owner-root-probe",
     "CONFIG_XNU_OWNER_ROOT_PROBE",
     "The owner crypto probe requires the qualified original prelinked crypto provider",
     lambda c: c.flag("CONFIG_XNU_OWNER_ROOT_PROBE")
     and (not c.flag("CONFIG_XNU_SOURCE_CORECRYPTO14")
          or c.text("CONFIG_XNU_CRYPTO_BOOTSTRAP", "source") != "prelinked")),
    ("owner-root-audit",
     "CONFIG_XNU_OWNER_ROOT_AUDIT",
     "The root-binding audit requires real owner-verified block crypto",
     lambda c: c.flag("CONFIG_XNU_OWNER_ROOT_AUDIT")
     and not c.flag("CONFIG_XNU_OWNER_ROOT_PROBE")
     and not c.flag("CONFIG_XNU_SOURCE_STORAGE")),
    ("owner-root-trust",
     "CONFIG_XNU_OWNER_ROOT_TRUST",
     "Owner root acceptance requires actual mounted-media binding and verified block storage",
     lambda c: c.flag("CONFIG_XNU_OWNER_ROOT_TRUST")
     and (not c.flag("CONFIG_XNU_OWNER_ROOT_AUDIT")
          or (not c.flag("CONFIG_XNU_NATIVE_VIRTIO_BLOCK")
              and not c.flag("CONFIG_XNU_SOURCE_STORAGE")))),
    ("adreno-firmware-probe",
     "CONFIG_XNU_ADRENO_FIRMWARE_PROBE",
     "The offline Adreno planner probe requires the qualified crypto build",
     lambda c: c.flag("CONFIG_XNU_ADRENO_FIRMWARE_PROBE")
     and not c.flag("CONFIG_XNU_SOURCE_CORECRYPTO14")),
    ("mockfs",
     "CONFIG_XNU_SOURCE_MOCKFS",
     "The offline executable-root fixture requires the real CPU/pthread components",
     lambda c: c.flag("CONFIG_XNU_SOURCE_MOCKFS")
     and (not c.flag("CONFIG_XNU_ARMCPU") or not c.flag("CONFIG_XNU_SOURCE_PTHREAD"))),
    ("source-pthread",
     "CONFIG_XNU_SOURCE_PTHREAD",
     "The current pthread source-link recipe requires XNU_SOURCE_CORECRYPTO14=1",
     lambda c: c.flag("CONFIG_XNU_SOURCE_PTHREAD")
     and not c.flag("CONFIG_XNU_SOURCE_CORECRYPTO14")),
)


def check_guards(script: str, problems: list[str]) -> None:
    for rule, switch, message, _ in RULES:
        if message not in script:
            problems.append(
                "build-xnu-4k-baseline.sh no longer says %r, so rule %r no longer mirrors it"
                % (message, rule)
            )


def check_config(cfg: Config, problems: list[str], warnings: list[str]) -> None:
    for rule, switch, message, predicate in RULES:
        if predicate(cfg):
            problems.append(
                "%s asks for %s, but the build script would stop with %r"
                % (CONFIG.relative_to(ROOT), switch, message)
            )
    if cfg.flag("CONFIG_XNU_NATIVE_RAM_BLOCK"):
        warnings.append(
            "CONFIG_XNU_NATIVE_RAM_BLOCK is on: the kernel expects the qualified storage closure again"
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--framework", type=pathlib.Path, default=DEFAULT_FRAMEWORK)
    args = parser.parse_args()

    script = baseline_path(args.framework).read_text(encoding="utf-8")
    cfg = Config(CONFIG.read_text(encoding="utf-8"))
    problems: list[str] = []
    warnings: list[str] = []
    check_guards(script, problems)
    check_config(cfg, problems, warnings)
    if problems:
        for problem in problems:
            print("FAIL:", problem)
        return 1
    for warning in warnings:
        print("note:", warning)
    print(
        "ok: the defconfig asks for no kernel feature whose build script guard it cannot satisfy "
        "(%d closure rules over %d CONFIG_XNU_* switches; RAM block, AES, virtio block, owner root "
        "probe/audit/trust, the Adreno firmware probe and the mockfs/pthread pair are all off or have "
        "their closure)"
        % (len(RULES), len(cfg.values))
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
