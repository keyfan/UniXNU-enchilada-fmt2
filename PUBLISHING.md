# Publishing the three repositories

The port lives in three working copies that are **not** on any server yet:

| directory | what it is | who needs it |
| --- | --- | --- |
| `UniXNU-enchilada-fmt2` | this device repository (board, `package/`, `dts/`, `scripts/`) | `unixnu --device` |
| `UniXNU-sdm845-common` | the SoC layer (`soc.toml`, `dts/sdm845.dtsi`, `components/`) | this repository's `feeds.toml`, `kind = "soc"` |
| `UniXNU-fmt2` | the framework fork (format 2, `components.toml`, `devices.toml`) | everybody; CI builds with it |

`scripts/check-publishing.py` is the gate: in draft mode it prints what each
placeholder will have to become (including the exact commit to paste) and exits
0; with `--published` it refuses anything left behind. The workflow runs draft
mode today.

## The order

1. **Push the SoC layer first**, because the device pin has to name its commit.

   ```sh
   cd UniXNU-sdm845-common
   git remote add origin https://github.com/<owner>/UniXNU-sdm845-common.git
   git push -u origin HEAD
   git rev-parse HEAD        # 40 hex digits: this is the pin
   ```

2. **Substitute the three tokens in this repository.** They exist because one
   commit has to land in two files, and a hand edit that replaced only one of
   them would leave `unixnu fetch` asking for a commit the feed never names
   (`scripts/check-manifests.py` refuses that state):

   * `feeds.toml`: `git = "REQUIRED_SOC_GIT_URL"` → `https://github.com/<owner>/UniXNU-sdm845-common.git`,
     `commit = "REQUIRED_SOC_COMMIT"` → the commit from step 1;
   * `soc.toml` (in the SoC repository): `"source_revision" = "REQUIRED_SOC_REVISION"` → the same commit.

   Delete the `local = "../UniXNU-sdm845-common"` line in `feeds.toml` in the
   same commit: a pinned source and a local fallback are two answers to one
   question, and the fallback wins silently on the machine that has it.

3. **Push the device repository.**

   ```sh
   cd UniXNU-enchilada-fmt2
   git remote add origin https://github.com/<owner>/UniXNU-enchilada-fmt2.git
   git push -u origin HEAD
   ```

4. **Add the catalog entry** to the framework's `devices.toml`. Without it
   `unixnu fetch --device` has nothing to name, and `--published` refuses the
   state:

   ```toml
   [[device]]
   name = "enchilada-fmt2"
   repository = "<owner>/UniXNU-enchilada-fmt2"
   title = "OnePlus 6 (enchilada, format 2)"
   title_zh = "一加 6（enchilada，format 2）"
   format = 2
   legacy_page = "link"
   repository_id = 0        # gh api repos/<owner>/UniXNU-enchilada-fmt2 --jq .id
   revision = "<device HEAD>"
   board = "enchilada"
   soc = "SDM845"
   os_profile = "ios-17.7.11-21H461"
   components = ["ArmCpu", "ArmDTPlatform", "XnuPrelink", "DarwinBoot",
                 "RamBlock", "VerifiedRoot", "GopFramebuffer", "ArmSmmu4K",
                 "Adreno650", "AdrenoPM4", "AdrenoFirmware", "Sdm845Gcc",
                 "Sdm845Gpucc", "Sdm845Dispcc"]
   record_state = "available"
   ```

   Two of those fields are checked against something real, not typed by eye:
   `revision` must equal the device checkout's `HEAD`, and every name in
   `components` must exist in `components.toml`. `repository_id` and
   `record_state` are the site's business; `check-publishing.py` only holds them
   to their shapes.

5. **Switch the gate.** Add `--published` to the workflow's publishing step (or
   set the flag in `scripts/run-checks.py`'s `CHECKS` row), and re-run
   `python scripts/run-checks.py`:

   ```sh
   python scripts/check-publishing.py --published
   ok: 1 feed source(s) and the manifests are a coherent published: ...
   ```

   What it refuses at that point, and why each one is a real `unixnu fetch`
   failure rather than a style opinion:

   | refusal | what the user would see without the check |
   | --- | --- |
   | a surviving `REQUIRED_SOC_*` token | `unixnu fetch` clones `REQUIRED_SOC_GIT_URL`, which is not a URL |
   | a pin that is not 40 hex digits | `git checkout 43dcd40` inside a blobless clone: "reference is not a tree" |
   | a pin that contradicts the checkout | a commit that exists nowhere, hours after the push |
   | a real URL with an unsubstituted pin | same as the first row, one layer deeper |
   | no catalog entry | `unixnu --device` cannot resolve the name at all |
   | a catalog `revision` that is not `HEAD` | the catalog installs the previous commit silently |
   | a component name `components.toml` does not define | `unixnu tree` fails at resolution, after the clone |

## What is *not* publishable yet

Four things in this repository are drafts and say so: the SoC pin (above), the
`REQUIRED_SOC_COMMIT`/`REQUIRED_SOC_GIT_URL` pair, and the two hardware
measurements the payload cannot take without a booting kernel (`MIGRATION.md`'s
"Not done yet"). Publishing the three repositories makes `unixnu fetch` and
`unixnu tree` work on Linux CI; it does not make the kernel boot.

The reverse problem is worth naming too: a published pin freezes the SoC layer,
so every later SoC commit needs a new device commit that moves the pin. That is
the cost of a feed, and it is cheaper than the alternative — a `local` fallback
on a machine that happens to have the draft, silently building something nobody
else can reproduce.