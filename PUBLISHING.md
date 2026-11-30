# Publishing the three repositories

All three are pushed as of 2026-11-30 (`keyfan/UniXNU-fmt2`,
`keyfan/UniXNU-sdm845-common`, `keyfan/UniXNU-enchilada-fmt2`, branch `main`).
This file stays as the record of the order and of the invariants the push
established.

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

2. **Substitute the two tokens in this repository.** `feeds.toml` carries both:

   * `git = "REQUIRED_SOC_GIT_URL"` → `https://github.com/<owner>/UniXNU-sdm845-common.git`,
   * `commit = "REQUIRED_SOC_COMMIT"` → the commit from step 1.

   `soc.toml` in the SoC repository names the same repository but carries **no
   revision**: a tree cannot contain the hash of the commit that contains it, and
   an earlier draft that repeated the commit there produced an invariant no
   commit could ever satisfy. `scripts/check-manifests.py` refuses a
   `source_revision` that reappears, and checks that the two manifests name the
   same repository.

   The `local = "../UniXNU-sdm845-common"` line is kept for offline work; the
   pin is authoritative on any machine that has both, because the resolver only
   falls back to `local` when the pin is still a placeholder.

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

The three repositories are pushed and the SoC pin is real, so `unixnu fetch` and
`unixnu tree` can resolve this board on a Linux CI checkout. What is still
missing is not in these manifests: the catalog entry in the framework's
`devices.toml` (step 4), and the two hardware measurements the payload cannot
take without a booting kernel (`MIGRATION.md`'s "Not done yet"). Publishing does
not make the kernel boot.

The reverse problem is worth naming too: a published pin freezes the SoC layer,
so every later SoC commit needs a new device commit that moves the pin. That is
the cost of a feed, and it is cheaper than the alternative — a `local` fallback
on a machine that happens to have the draft, silently building something nobody
else can reproduce.