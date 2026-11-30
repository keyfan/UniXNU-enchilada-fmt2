#!/usr/bin/env python3
# Copyright (c) 2026 The UniXNU authors. SPDX-License-Identifier: BSD-2-Clause-Patent
"""Is this device repository publishable as it stands?

The other checkers hold the trees and the modules to the hardware.  This one
holds the *manifests* to the day the three draft repositories become public, and
it exists because that day changes four files at once:

* ``feeds.toml`` -- ``REQUIRED_SOC_GIT_URL`` and ``REQUIRED_SOC_COMMIT`` become a
  real URL and the SoC repository's commit, and the ``local`` fallback goes away;
* ``soc.toml`` -- names the same repository but carries no revision: a tree
  cannot hold the hash of the commit that contains it, so the feed is the only
  pin (an earlier draft repeated the commit there, which could never be true);
* ``devices.toml`` (the framework's catalog) -- a ``[[device]]`` entry names the
  repository, its commit, the board, the SoC and the components;
* the git remotes -- a device repository has no ``origin`` until it is pushed,
  and a pin that does not equal the checkout it came from is the failure that
  costs the most time (``unixnu fetch`` reports a missing commit, not a stale
  one).

``scripts/check-manifests.py`` already proves the three manifests agree with
each other and that a placeholder still has a local draft to fall back on.  This
check adds the shapes (a URL that GitHub would accept, a 40-digit commit), the
local HEAD every pin must match once it stops being a placeholder, and the
catalog entry the device does not have yet.

Two modes:

* default (draft) -- placeholders are reported with the value they need when
  their repository is published, and nothing fails as long as every placeholder
  still has a real fallback.  This is what runs in CI today.
* ``--published`` -- placeholders, a pin that contradicts its checkout, a
  missing catalog entry or a missing ``origin`` fail.  Flip it on with the first
  push; ``PUBLISHING.md`` lists the order.

Usage: ``python scripts/check-publishing.py [--published]``.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOC = ROOT.parent / "UniXNU-sdm845-common"
FRAMEWORK = ROOT.parent / "UniXNU-fmt2"

BOARD = ROOT / "board.toml"
FEEDS = ROOT / "feeds.toml"
SOC_MANIFEST = SOC / "soc.toml"
CATALOG = FRAMEWORK / "devices.toml"
COMPONENTS = FRAMEWORK / "components.toml"

PLACEHOLDER = re.compile(r"^REQUIRED_[A-Z0-9_]+$")
TOKEN = re.compile(r"REQUIRED_[A-Z0-9_]+")
GIT_URL = re.compile(r"^https://[A-Za-z0-9.\-]+/[A-Za-z0-9._\-]+/[A-Za-z0-9._\-]+(?:\.git)?$")
COMMIT = re.compile(r"^[0-9a-f]{40}$")

# The placeholder pair a publish substitutes in feeds.toml.  soc.toml used to carry
# a third (REQUIRED_SOC_REVISION); it cannot hold a true value, so it is gone and
# any reappearance is a failure.
PIN_TOKENS = ("REQUIRED_SOC_GIT_URL", "REQUIRED_SOC_COMMIT")


def normalise_url(url):
    if not isinstance(url, str):
        return None
    text = url.strip().rstrip("/")
    if text.endswith(".git"):
        text = text[:-4]
    return text.lower()


def git_executable():
    candidate = os.environ.get("UNIXNU_GIT") or shutil.which("git")
    if candidate:
        return candidate
    portable = ROOT.parents[1] / "tools" / "PortableGit" / "cmd" / "git.exe"
    return str(portable) if portable.is_file() else None


GIT = git_executable()


def git(*args, cwd=ROOT):
    if not GIT:
        return None
    try:
        run = subprocess.run([GIT, *args], cwd=str(cwd), capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    return run.stdout.strip() if run.returncode == 0 else None


def head(directory, notes, label):
    if not directory.is_dir():
        notes.append(f"{label}: {directory.name} is not next to this repository")
        return None
    if GIT is None:
        notes.append(f"{label}: git was not found, so the local HEAD could not be read")
        return None
    value = git("rev-parse", "HEAD", cwd=directory)
    if value is None:
        notes.append(f"{label}: {directory.name} is not a git checkout")
        return None
    return value


def origin(directory):
    return git("remote", "get-url", "origin", cwd=directory)


def repository_of(url):
    """``https://github.com/owner/name(.git)`` -> ``owner/name``."""
    if not url:
        return None
    tail = url.rstrip("/")
    if tail.endswith(".git"):
        tail = tail[:-4]
    parts = tail.split("/")
    if len(parts) < 2:
        return None
    return "/".join(parts[-2:])


def load(path):
    return tomllib.loads(path.read_bytes().decode("utf-8"))


def check_feed(failures, notes, source, soc_head, published):
    name = source.get("name")
    kind = source.get("kind")
    where = f"feeds.toml source {name!r}"
    url = source.get("git")
    pin = source.get("commit")
    local = source.get("local")

    if url is None or pin is None:
        failures.append(f"{where}: needs both git and commit, or unixnu fetch would ask the catalog for them")
        return
    if PLACEHOLDER.match(url):
        notes.append(f"{where}: git is {url}; when the repository is published this becomes "
                     f"https://github.com/<owner>/{'UniXNU-sdm845-common' if kind == 'soc' else '<name>'} "
                     f"(a placeholder is only legal while a local draft exists)")
        if not local:
            failures.append(f"{where}: git is {url} and there is no local draft; nothing can resolve this source")
        if kind == "soc" and soc_head:
            notes.append(f"{where}: pin {pin} -> {soc_head} (the SoC checkout's HEAD; this feed is the "
                         f"only pin, soc.toml names the repository but no revision)")
    elif not GIT_URL.match(url):
        failures.append(f"{where}: git {url!r} is neither a REQUIRED_ placeholder nor an https://host/owner/name URL; "
                        "unixnu fetch would treat it as a path")

    if PLACEHOLDER.match(pin) and not PLACEHOLDER.match(url):
        failures.append(f"{where}: git is a real URL and commit is still {pin}; "
                        "a published source with an unsubstituted pin is a fetch that can never resolve")
    elif not PLACEHOLDER.match(pin) and not COMMIT.match(pin):
        failures.append(f"{where}: commit {pin!r} is not 40 lowercase hex digits")

    if local:
        draft = (ROOT / local).resolve()
        if not draft.is_dir():
            failures.append(f"{where}: local draft {local} does not exist")
        elif not PLACEHOLDER.match(pin) and soc_head:
            if kind == "soc" and pin != soc_head:
                failures.append(f"{where}: pins {pin} but {draft.name} is at {soc_head}; "
                                "unixnu fetch would look for a commit this draft does not have")
    if published and (PLACEHOLDER.match(url) or PLACEHOLDER.match(pin)):
        failures.append(f"{where}: still a placeholder in --published mode")


def check_tokens(failures, notes, published):
    for path in (BOARD, FEEDS, SOC_MANIFEST):
        if not path.is_file():
            continue
        found = sorted({token for token in TOKEN.findall(path.read_bytes().decode("utf-8"))})
        for token in found:
            if token not in PIN_TOKENS:
                failures.append(f"{path.name}: unknown placeholder {token}; the publish substitution only knows "
                                + ", ".join(PIN_TOKENS))
            elif published:
                failures.append(f"{path.name}: {token} survives --published mode; replace it with the pushed value")
    if not published:
        notes.append("the publish substitution replaces "
                     + " and ".join(PIN_TOKENS) + " in feeds.toml (git and commit); soc.toml names the repository only")


def check_catalog(failures, notes, board_name, device_head, published):
    if not CATALOG.is_file():
        notes.append(f"the framework catalog {CATALOG} is not present; the [[device]] entry cannot be read")
        return None
    entries = load(CATALOG).get("device", [])
    candidates = [entry for entry in entries
                  if entry.get("board") == board_name and entry.get("format") == 2]
    ours = [entry for entry in candidates
            if (repository_of(entry.get("repository") or "") or "").endswith("UniXNU-enchilada-fmt2")]
    if not ours:
        notes.append(f"devices.toml has no [[device]] entry for a format-2 {board_name} repository named "
                     f"UniXNU-enchilada-fmt2 ({len(candidates)} format-2 {board_name} entr(y/ies) exist, none ours); "
                     "the entry needs repository, repository_id, revision, board, soc, os_profile, components and "
                     "record_state, with revision = the device HEAD" + (f" ({device_head})" if device_head else ""))
        if published:
            failures.append("--published mode needs the catalog entry: unixnu fetch --device resolves the repository "
                            "from it, so a device nobody can name is a device nobody can fetch")
        return None

    entry = ours[0]
    name = entry.get("name")
    repository = entry.get("repository") or ""
    if repository_of(repository) != repository:
        failures.append(f"devices.toml {name}: repository {repository!r} is not owner/name")
    revision = entry.get("revision") or ""
    if not COMMIT.match(revision):
        failures.append(f"devices.toml {name}: revision {revision!r} is not 40 lowercase hex digits")
    elif device_head and revision != device_head:
        failures.append(f"devices.toml {name}: revision {revision} but the device checkout is at {device_head}")
    if not isinstance(entry.get("repository_id"), int):
        failures.append(f"devices.toml {name}: repository_id must be the numeric id GitHub assigns "
                        "(gh api repos/<owner>/<name> --jq .id)")
    if entry.get("record_state") not in ("available", "invalid", "missing"):
        failures.append(f"devices.toml {name}: record_state {entry.get('record_state')!r} is not one of "
                        "available, invalid, missing")

    profile = entry.get("os_profile")
    if profile:
        profiles = list((FRAMEWORK / "profiles" / "os").glob(f"{profile}*")) if (FRAMEWORK / "profiles" / "os").is_dir() else []
        if not profiles:
            failures.append(f"devices.toml {name}: os_profile {profile!r} has no profiles/os/{profile} directory")
    else:
        failures.append(f"devices.toml {name}: a format-2 entry needs os_profile")

    known = {component.get("id") for component in load(COMPONENTS).get("component", [])} if COMPONENTS.is_file() else set()
    for identifier in entry.get("components") or []:
        if known and identifier not in known:
            failures.append(f"devices.toml {name}: component {identifier!r} is not in components.toml")
    if not entry.get("components"):
        failures.append(f"devices.toml {name}: a format-2 entry lists the components it selects")
    return entry


def check_remotes(failures, notes, published, catalog_entry):
    label = "device repository"
    url = origin(ROOT)
    if url is None:
        notes.append(f"{label}: no origin remote yet; push it before --published can name a repository "
                     f"(the catalog entry would say {catalog_entry.get('repository') if catalog_entry else '<owner>/UniXNU-enchilada-fmt2'})")
        if published:
            failures.append(f"{label}: --published mode expects an origin remote and a pushed commit")
        return
    notes.append(f"{label}: origin {repository_of(url) or url}")
    if catalog_entry is not None:
        declared = repository_of(catalog_entry.get("repository") or "")
        if declared and repository_of(url) != declared:
            failures.append(f"devices.toml names {declared} but the device checkout's origin is {origin(ROOT)}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--published", action="store_true",
                        help="refuse placeholders, a stale pin, a missing catalog entry and a missing origin")
    parser.add_argument("--device", metavar="DIR", help="device repository (default: this checkout)")
    parser.add_argument("--soc", metavar="DIR", help="SoC layer next to the device repository")
    parser.add_argument("--framework", metavar="DIR", help="framework checkout holding devices.toml")
    args = parser.parse_args(argv)

    # scripts/run-checks.py passes the three roots to every check that declares
    # needs_soc, so honour them instead of insisting on the sibling layout.
    global ROOT, SOC, FRAMEWORK, BOARD, FEEDS, SOC_MANIFEST, CATALOG, COMPONENTS
    if args.device:
        ROOT = Path(args.device).resolve()
    if args.soc:
        SOC = Path(args.soc).resolve()
    if args.framework:
        FRAMEWORK = Path(args.framework).resolve()
    BOARD, FEEDS = ROOT / "board.toml", ROOT / "feeds.toml"
    SOC_MANIFEST = SOC / "soc.toml"
    CATALOG, COMPONENTS = FRAMEWORK / "devices.toml", FRAMEWORK / "components.toml"

    failures, notes = [], []
    board = load(BOARD)
    board_name = (board.get("board") or {}).get("name") or board.get("name")
    device_head = head(ROOT, notes, "device repository")
    soc_head = head(SOC, notes, "soc repository")

    feeds = load(FEEDS)
    sources = feeds.get("source", [])
    if not sources:
        failures.append("feeds.toml has no [[source]] table")
    for source in sources:
        check_feed(failures, notes, source, soc_head, args.published)

    if SOC_MANIFEST.is_file():
        manifest = load(SOC_MANIFEST)
        section = manifest.get("soc") or {}
        if "source_revision" in section:
            failures.append("soc.toml has a source_revision; a tree cannot name the commit that contains it - "
                            "feeds.toml is the only pin")
        repository = section.get("source_repository")
        pins = [source.get("git") for source in sources if source.get("kind") == "soc"]
        if pins and repository is not None and normalise_url(repository) != normalise_url(pins[0]):
            failures.append(f"soc.toml names the repository {repository!r} but feeds.toml fetches {pins[0]!r}")
    else:
        notes.append(f"{SOC_MANIFEST} is not present; the SoC manifest cannot be read")

    check_tokens(failures, notes, args.published)
    entry = check_catalog(failures, notes, board_name, device_head, args.published)
    check_remotes(failures, notes, args.published, entry)

    for note in notes:
        print(f"note: {note}")
    for failure in failures:
        print(f"FAIL: {failure}")
    if failures:
        print(f"publishing: {len(sources)} feed source(s), {len(failures)} problem(s) in {'published' if args.published else 'draft'} mode")
        return 1
    state = "published" if args.published else "draft"
    print(f"ok: {len(sources)} feed source(s) and the manifests are a coherent {state}: every pin names "
          f"40 lowercase hex digits or a placeholder with a local draft, no pin contradicts its checkout, "
          f"the SoC manifest names the repository the feed fetches, and no URL has a shape unixnu fetch "
          f"would reject")
    return 0


if __name__ == "__main__":
    sys.exit(main())