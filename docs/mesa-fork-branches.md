# Branches for our patches on the Mesa fork

`rusmitkov/mesa` is public and SSH-reachable (`ssh -T git@ssh.gitlab.freedesktop.org`
answers `Welcome to GitLab, @rusmitkov!`). Its own `main` was `860402aa` (2026-12-08)
when this was written; the branches below are cut from upstream `main` `a2307d8`
(2026-12-13), which was fetched into the same clone.

No merge request was opened. Mesa's rules put the MR text and the submitter's
judgement on the person, and forbid autonomous activity on MRs; the branch is the
handoff point.

## Branches

| branch | commits | evidence | next |
|---|---|---|---|
| `rm/tu-sparse-unbind` | 2: `tu: do not report an address for a NULL buffer binding`, `tu: handle a NULL image binding without swapchain info` | A740 probe `rc=139 -> 0`, both with and without `VK_EXT_device_address_binding_report`; `dEQP-VK.sparse_resources.*` 6332 Pass / 0 Fail / 13070 NotSupported; `dEQP-VK.memory.binding.*` 6444 / 0 / 13294 | **local-only, not an MR**: both calls are invalid usage (`01030` + `memory-parameter` for buffers, `01045` + `01632` for images), and no real client passes a NULL binding; the guards stay in the release/Android stack |
| `rm/tu-sparse-residency` | 1: `tu: keep sparse residency self-consistent` | `dEQP-VK.sparse_resources.*` 2144 -> 6332 Pass, 0 Fail both arms; curated 953-case list unchanged; A740 probes byte-identical | **first MR**: `https://gitlab.freedesktop.org/rusmitkov/mesa/-/merge_requests/new?merge_request%5Bsource_branch%5D=rm%2Ftu-sparse-residency`; say in the description that a8xx sparse CTS was not re-run |
| `rm/nir-offset-wrap` | 1: `nir/lower_explicit_io: keep the 32-bit offset wrap with offset_shift` | context check only: `git apply` onto `cad5ef5553b`; no build, no device | **do not open an MR** until it is built and a device or CTS run exists |

Pushed 2026-12-13; the sparse branches were rewritten on 2026-12-14 to trim
the commit messages and the authored code comments (functional code unchanged).
On 2026-12-15 the two unbind patches were rewritten again to drop the incorrect
"legal unbind" claim and the non-existent `01034`/`01054` VUIDs, and
`rm/tu-sparse-unbind` was deleted from the fork: those guards are local-only.
Also on 2026-12-15 the residency branch was squashed to one commit,
`01e30fd28c8`: `0051` deletes the create-time check that `0004` adds, and a
series that adds a check and then removes it is not bisectable, so shipping the
pair as it was would have shown reviewers a 962-fail commit. The same pass cut
the commit body and the authored comments to what the code cannot say itself;
the tree is `9bb19644658`, the measured two-commit tree with comment text only
changed. Remote tips now: `rm/tu-sparse-residency` `01e30fd28c8`,
`rm/nir-offset-wrap` `69441481066c`; each is 0 commits behind `upstream/main`
`a2307d8`. The sparse
branches were force-pushed with `--force-with-lease` before any MR existed. The
first rewrite had already renamed the gate-lift subject: the change is common
code (it removes a condition, not a gen2 branch) and its subject now says so.
The first push needed a full-history clone first: GitLab rejects pushes from a
shallow repository (`shallow update not allowed`), so the depth-1 clone was
unshallowed before the branches went up.

The four patch files carry the short Mesa message above a `---` fold and keep
the original measurement prose below it. `scripts/apply-patch-stack.sh` stops at
the `---`, so a branch rebuilt from them gets the short message; `git apply`
ignores the prose. `0075`/`0077` were re-checked at `adb5358d556` and at
`a2307d8` on 2026-12-15 after the rewrite; the diffs still touch only comment
lines. `0004`/`0051` were re-exported the same day with the shortened comments
and apply in order at `a2307d8` to exactly the branch tree `9bb19644658`. The
patch files stay split because the Android and release stacks apply them to a
different base, but the fork branch carries them as one commit: the two are a
remove-and-replace of the same check, not two changes.

The four sparse patches are this repository's own (author `keks2293`), so they can
be submitted under Mesa's MIT license. They were exported against `adb5358d556` and
apply without fuzz onto `a2307d8`; that is what `git apply --check` reported for
each file on 2026-12-13.

## What Mesa asks for

From [Submitting Patches](https://docs.mesa3d.org/submittingpatches.html):

- **One merge request per logical change.** Commits inside it must each build and
  be bisectable; a commit should touch one Mesa component where possible and never
  mix formatting with behaviour. No fixup commits in a pushed series.
- **Rebase, do not merge.** `git rebase -i origin/main`; the branch stays a clean
  series.
- **Personal fork, never `main`.** MRs come from the fork; pushing to `main` is
  forbidden, and the merge is done by assigning the MR to `@marge-bot`.
- **Title and commit prefix** name the module (`freedreno:`, `nir:`, `tu:`), first
  line <= 75 columns, body says why. `Fixes:` for a regression, `Closes:` for an
  issue.
- **Testing** per commit: the tree builds, `meson test`, and where possible
  dEQP/Vulkan CTS or a device run. An MR without test evidence is a draft.
- **AI disclosure.** `Assisted-by: LLM` when AI took part in decisions or code,
  `Generated-by: LLM` when it wrote almost everything. The submitter must
  understand the change, write the MR text in their own words, and interact with
  reviewers directly; autonomous MR activity is explicitly not allowed.
- **License.** Mesa takes contributions under MIT. Code from GPL-3.0 projects
  cannot be sent as-is; it has to come from its authors or be an independent
  implementation.

## License gate, now checked against each source

| source | license | what that means here |
|---|---|---|
| this repository's patches | no license file; author `keks2293` | the author can submit them under MIT |
| `The412Banner/Banners-Turnip` | GPL-3.0 | nothing from it can be sent to Mesa as-is |
| `Droid-Deck/Drivers` | GPL-3.0 | its NIR/IR3 patches cannot be sent as-is |
| `WinNative-Emu/Drivers` | GPL-3.0 | Max's mesh-shader, wave32 and A8xx hang series cannot be sent as-is |
| `Vauzi-17/710` | GPL-3.0 | the A710/A720 entries cannot be sent as-is |
| whitebelyash's `turnip/gen8` commits | Mesa-fork lineage (MIT), distributed inside a GPL-3.0 repo | the code's own license is compatible, but the authors should be asked before someone else submits their series |

So the branches that reach an A740 through Banners' recipes are not upstream
candidates; only the sparse fixes above and the NIR wrap are ours.

## Topic branches still to build

| branch | contents | blocker |
|---|---|---|
| `rm/freedreno-a8xx-gen8` | the 11-commit gen8 stack, then A825/A850 entries, shared-mem and double-threadsize follow-ups | GPL-3.0 distribution / authorship; also carries `HACK:` commits that are not upstream material |
| `rm/freedreno-winnative` | mesh-shader emulation, wave32 subgroups, three A8xx hang fixes, DD shuffle broadcast | GPL-3.0 |
| `rm/freedreno-a710-720` | A710/A720/A722 device entries and the UBWC gralloc detection | GPL-3.0; coordinate with Vauzi-17 |
| `rm/android-ndk-r29` | `0902`, Bionic stub and NDK r29 build fixes | Android-only, out of Mesa's scope; keep local |

Dependency order inside the A8xx work: `0001 -> 0002`, then `0003`, `0004`, `0005`,
and the shuffle fix after `0002` (`make_shuffle_mixed` builds on the half-subgroup
change). The gen8 commits keep their own order; A825/A850/shared-mem/double-threadsize
go after them because they edit the same device table.

## Build branches

The Android legs are recipes, not review units. When the build tree exists, cut one
branch per leg from the same base and record the tree hash next to the artefact:

| branch | base | contents |
|---|---|---|
| `rm/android-standard` | `cad5ef5` | `0902` only |
| `rm/android-a8xx` | `cad5ef5` | `0902` + winnative + gen8 |
| `rm/android-710-720` | `cad5ef5` | `0902` + A710/A720 |
| `rm/android-aio` | `cad5ef5` | `0902` + winnative + gen8 + A710/A720 + D32S8 |

They are never opened as MRs.

## Commands

```sh
git clone git@ssh.gitlab.freedesktop.org:rusmitkov/mesa.git
cd mesa
git remote add upstream https://gitlab.freedesktop.org/mesa/mesa.git
git fetch upstream

git switch -c rm/topic upstream/main
# ... commits ...
git push -u origin rm/topic
```

Keep the fork in sync before cutting a branch: `git fetch upstream && git switch main &&
git merge --ff-only upstream/main && git push origin main`.

For an MR: title prefixed with the module, target `main` for a topic branch, target
the dependency branch for a stacked series and say so in the description, and tick
*Allow commits from members who can merge to the target branch*. Draft it until the
device run exists.
