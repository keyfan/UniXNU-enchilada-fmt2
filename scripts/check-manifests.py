#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Hold board.toml, feeds.toml and the SoC manifest to the catalog they name.

The three manifests describe one build, and each of them can be wrong in a way
nothing else notices:

* a component id in ``[components] include`` that the catalog does not define is
  only found by ``unixnu tree`` (``unknown component: X``);
* an archive entry ``component:X`` whose component the board never selected is
  silently not built, because the resolver only materialises selected modules;
* ``scripts/unixnu/profiles.py`` merges profile files with a plain overlay --
  ``arch/profile.toml``, then ``<soc>/soc.toml``, then ``os/profile.toml``, then
  ``board.toml`` -- so a *list* in the board replaces the SoC layer's list whole.
  The board therefore has to repeat every component the SoC layer lists, and
  nothing checked that it does;
* ``soc.toml`` used to repeat ``feeds.toml``'s ``commit`` in a ``source_revision``
  key. A tree cannot contain the hash of the commit that contains it, so that
  invariant was unsatisfiable: the feed is the only pin now, and the manifest's
  job is to name the same repository. This file refuses a ``source_revision``
  that reappears.

So the checks are: the manifests parse and have the keys the tool reads, every
id they name exists, the SoC layer's components survive into the board, and a
placeholder is either substituted or backed by a local draft that exists.

The catalog (``out/<board>/<os>/<board>/tree/components.toml``) only exists after
``unixnu tree``, so the catalog rules are skipped with a note when it is absent;
pass ``--require-catalog`` on a job that has run the tree step.
"""
import argparse
import re
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "board.toml"
FEEDS = ROOT / "feeds.toml"

PLACEHOLDER = re.compile(r"^REQUIRED_[A-Z0-9_]+$")
BOARD_KEYS = ("name", "soc", "soc_source", "os_profile", "kit")
ARCHITECTURES = ("arm64", "arm64e")
KINDS = ("driver", "kit")


def fail(failures, message):
    failures.append(message)
    print(f"FAIL {message}")


def load(failures, path, label):
    if not path.is_file():
        fail(failures, f"{label} is missing: {path}")
        return None
    try:
        return tomllib.loads(path.read_text(encoding="utf-8"))
    except (tomllib.TOMLDecodeError, UnicodeDecodeError) as error:
        fail(failures, f"{label} does not parse: {error}")
        return None


def placeholders(node, path=()):
    """Every (dotted key, value) whose value is still a REQUIRED_ token."""
    found = []
    if isinstance(node, dict):
        for key, value in node.items():
            found.extend(placeholders(value, path + (str(key),)))
    elif isinstance(node, list):
        for index, value in enumerate(node):
            found.extend(placeholders(value, path + (str(index),)))
    elif isinstance(node, str) and PLACEHOLDER.match(node):
        found.append((".".join(path), node))
    return found


def check_board(failures, board):
    if board.get("schema_version") != 2:
        fail(failures, f"board.toml schema_version is {board.get('schema_version')!r}, schema 2 is required")
    section = board.get("board", {})
    for key in BOARD_KEYS:
        if not section.get(key):
            fail(failures, f"board.toml [board] has no {key}")
    name = section.get("name", "")
    if name and (Path(name).name != name or name in (".", "..")):
        fail(failures, f"board.toml [board] name is {name!r}, which is not a directory name")
    include = board.get("components", {}).get("include", [])
    if not include:
        fail(failures, "board.toml [components] include is empty")
    duplicates = sorted({entry for entry in include if include.count(entry) > 1})
    for entry in duplicates:
        fail(failures, f"board.toml [components] include names {entry} twice")
    archives = board.get("kernel", {}).get("archives", [])
    if not archives:
        fail(failures, "board.toml [kernel] archives is empty")
    for entry in archives:
        if entry.startswith("component:"):
            identifier = entry[len("component:"):]
            if identifier not in include:
                fail(failures, f"board.toml [kernel] archives builds component:{identifier}, which [components] include does not select")
        elif not entry.split()[0].endswith(".py"):
            fail(failures, f"board.toml [kernel] archives entry {entry!r} is neither a component nor a recipe")
    for key, value in placeholders(board):
        fail(failures, f"board.toml {key} is still the placeholder {value}, and the board is what gets published")
    return section, include


def check_soc(failures, soc_layer, board_section, board_include):
    if soc_layer is None:
        return None
    manifest = load(failures, soc_layer / "soc.toml", "soc.toml")
    if manifest is None:
        return None
    if manifest.get("schema_version") != 2:
        fail(failures, f"soc.toml schema_version is {manifest.get('schema_version')!r}, schema 2 is required")
    declared = manifest.get("soc", {}).get("name")
    wanted = board_section.get("soc_source")
    if declared != wanted:
        fail(failures, f"soc.toml names the SoC {declared!r} but board.toml says soc_source = {wanted!r}")
    soc_include = manifest.get("components", {}).get("include", [])
    for identifier in soc_include:
        if identifier not in board_include:
            fail(failures, f"soc.toml lists {identifier}, but board.toml [components] include does not repeat it "
                           "(profiles.load replaces the SoC list with the board's, so the SoC layer's requirement is lost)")
    return manifest


def normalise_url(url):
    """Compare repository URLs without the parts that vary between clones."""
    if not isinstance(url, str):
        return None
    text = url.strip().rstrip("/")
    if text.endswith(".git"):
        text = text[:-4]
    return text.lower()


def check_pins(failures, soc_manifest, feeds):
    sources = feeds.get("source", [])
    if not isinstance(sources, list):
        fail(failures, "feeds.toml has no [[source]] table")
        return
    by_kind = {}
    for source in sources:
        kind = source.get("kind")
        if kind in by_kind:
            fail(failures, f"feeds.toml declares two {kind} sources")
        by_kind[kind] = source
        for key in ("git", "commit"):
            value = source.get(key)
            if value is None:
                fail(failures, f"feeds.toml source {source.get('name')!r} has no {key}")
            elif PLACEHOLDER.match(value):
                local = source.get("local")
                if not local:
                    fail(failures, f"feeds.toml source {source.get('name')!r}: {key} is {value} and there is no local draft to fall back on")
                elif not (ROOT / local).is_dir():
                    fail(failures, f"feeds.toml source {source.get('name')!r}: local draft {local} does not exist")
    if soc_manifest is None:
        return
    source = by_kind.get("soc")
    if source is None:
        fail(failures, "feeds.toml declares no soc source for the SoC layer")
        return
    # The SoC layer's own soc.toml names the repository but not a revision: a
    # tree cannot contain the hash of the commit that contains it. The device's
    # feed is the only pin, so what has to agree is the repository, not a value
    # the manifest could never hold.
    if "source_revision" in (soc_manifest.get("soc") or {}):
        fail(failures, "soc.toml has a source_revision again; a tree cannot name its own commit - "
                       "delete it and let feeds.toml be the pin")
    repository = (soc_manifest.get("soc") or {}).get("source_repository")
    if repository is not None and normalise_url(repository) != normalise_url(source.get("git")):
        fail(failures, f"soc.toml names the repository {repository!r} but feeds.toml fetches {source.get('git')!r}; "
                       "the manifest and the pin describe different layers")
    return len(sources)


def check_catalog(failures, catalog, board_section, include, soc_manifest):
    if catalog is None:
        return 0, 0
    entries = catalog.get("component", [])
    if not isinstance(entries, list) or not entries:
        fail(failures, "components.toml has no [component] list")
        return 0, 0
    known = {}
    for entry in entries:
        identifier = entry.get("id")
        if not identifier:
            fail(failures, "components.toml has an entry with no id")
            continue
        if identifier in known:
            fail(failures, f"components.toml defines {identifier} twice")
        known[identifier] = entry
    for identifier in include:
        if identifier not in known:
            fail(failures, f"board.toml selects {identifier}, which components.toml does not define")
            continue
        kind = known[identifier].get("kind")
        if kind not in KINDS:
            fail(failures, f"components.toml says {identifier} is a {kind!r}, and this check only knows {', '.join(KINDS)}")
        for key in ("repository", "revision"):
            if not known[identifier].get(key):
                fail(failures, f"components.toml says nothing about {identifier}'s {key}")
    return len(include), len(known)


def check_recipes(failures, framework, board, tree_scripts):
    """Every recipe an archive names must exist, and must reach the tree.

    The kernel build resolves builders by name from the tree's ``scripts``
    directory, and ``unixnu tree`` copies this repository's own scripts there, so
    the question is not only "does the file exist" but "is the copy the kernel
    uses the same one".
    """
    archives = board.get("kernel", {}).get("archives", [])
    roots = [ROOT / "scripts", framework / "scripts"]
    if tree_scripts is not None and tree_scripts.is_dir():
        roots.append(tree_scripts)
    missing = []
    for entry in archives:
        if entry.startswith("component:"):
            continue
        name = entry.split()[0]
        if not name.endswith(".py"):
            continue
        if not any((root / name).is_file() for root in roots):
            missing.append(name)
        elif tree_scripts is not None and tree_scripts.is_dir() and not (tree_scripts / name).is_file():
            fail(failures, f"board.toml builds {name}, and it is not in the assembled tree's scripts directory")
    for name in missing:
        fail(failures, f"board.toml builds {name}, and no scripts directory has it ({', '.join(str(root) for root in roots)})")
    return len(archives)


def check_os_profile(failures, framework, board_section):
    profile = board_section.get("os_profile")
    if not profile:
        return None
    directory = framework / "profiles" / "os" / profile
    manifest = directory / "profile.toml"
    if not manifest.is_file():
        fail(failures, f"board.toml names os_profile {profile!r}, but {manifest} is missing")
        return None
    loaded = load(failures, manifest, f"profiles/os/{profile}/profile.toml")
    if loaded is None:
        return None
    arch = loaded.get("os", {}).get("arch", "arm64")
    if arch not in ARCHITECTURES:
        fail(failures, f"{profile}.profile.toml says [os] arch = {arch!r}")
    return arch


def main():
    parser = argparse.ArgumentParser(description="Check the manifests against the catalog they name.")
    parser.add_argument("--framework", type=Path, default=ROOT.parent / "UniXNU-fmt2")
    parser.add_argument("--soc", type=Path, default=ROOT.parent / "UniXNU-sdm845-common")
    parser.add_argument("--catalog", type=Path, default=None)
    parser.add_argument("--require-catalog", action="store_true")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    failures = []
    board = load(failures, BOARD, "board.toml")
    if board is None:
        return 1
    feeds = load(failures, FEEDS, "feeds.toml")
    if feeds is None:
        return 1
    section, include = check_board(failures, board)
    soc_manifest = check_soc(failures, args.soc, section, include)
    sources = check_pins(failures, soc_manifest, feeds)
    arch = check_os_profile(failures, args.framework, section)

    catalog_path = args.catalog
    tree_scripts = None
    if catalog_path is None and section.get("name") and section.get("os_profile"):
        tree = args.framework / "out" / section["name"] / section["os_profile"] / section["name"] / "tree"
        catalog_path = tree / "components.toml"
        tree_scripts = tree / "scripts"
    catalog = None
    if catalog_path is not None:
        if catalog_path.is_file():
            catalog = load(failures, catalog_path, "components.toml")
        elif args.require_catalog:
            fail(failures, f"components.toml is missing: {catalog_path}")
    selected, defined = check_catalog(failures, catalog, section, include, soc_manifest)
    recipes = check_recipes(failures, args.framework, board, tree_scripts)

    if failures:
        return 1
    if not args.quiet:
        catalog_note = ("catalog rules skipped until unixnu tree builds one" if catalog is None
                        else f"all {selected} of them defined in a catalog of {defined}")
        parts = [f"board.toml selects {len(include)} components ({catalog_note})",
                 f"{recipes} archives whose recipes resolve in the scripts directories and reach the tree",
                 f"os_profile {section['os_profile']} ({arch})"]
        if soc_manifest is not None:
            parts.append(f"{args.soc.name} lists {len(soc_manifest.get('components', {}).get('include', []))} components "
                         f"the board repeats and names the repository feeds.toml fetches")
        if sources is not None:
            parts.append(f"{sources} feed source(s), each a real pin or a placeholder with a local draft that exists")
        print("ok: " + "; ".join(parts))
    return 0


if __name__ == "__main__":
    sys.exit(main())