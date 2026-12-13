# Branches for our patches on the Mesa fork

The fork is `rusmitkov/mesa` (public, forked from `mesa/mesa` on 2026-12-08). At the time of
writing its `main` is `860402aa` (2026-12-08), five days behind the pin this repository builds
against (`cad5ef5553b`, 2026-12-13), and it has no working branch yet.

Nothing here is pushed: this is the layout to create, and the rules that decide it.

## What Mesa asks for

From [Submitting Patches](https://docs.mesa3d.org/submittingpatches.html):

- **One merge request per logical change.** Commits inside it must each build and be bisectable;
  a commit should touch one Mesa component where possible and never mix formatting with
  behaviour. No fixup commits in a pushed series.
- **Rebase, do not merge.** `git rebase -i origin/main`; the branch must stay a clean series.
- **Personal fork, never `main`.** MRs come from the fork; pushing to `main` is forbidden, and
  the merge is done by assigning the MR to `@marge-bot`.
- **Title and commit prefix** name the module (`freedreno:`, `nir:`, `tu:`), first line <= 75
  columns, body says why. `Fixes:` for a regression, `Closes:` for an issue.
- **Testing** before submission: the tree builds per commit, `meson test`, and where possible
  dEQP/Vulkan CTS or a device run. An MR with no test evidence is a draft.
- **AI disclosure.** `Assisted-by: LLM` when AI took part in decisions or code, `Generated-by:
  LLM` when it wrote almost everything. The submitter must understand the change, write the
  text in their own words, and interact with reviewers directly; autonomous MR activity is
  explicitly not allowed.
- **License.** Mesa takes contributions under MIT. Code from GPL-3.0 projects (Banners-Turnip,
  Droid-Deck/Drivers) cannot be sent as-is; it has to come from its authors, or be an
  independent implementation. This is the gate that decides which branches below are MR
  candidates and which stay local.

## Two layers of branches

Do not make one branch per Android leg. A leg is a build recipe; a branch is a reviewable
change. Keep them separate:

1. **Topic branches**, cut from `main`, one per logical series. These are the only MR
   candidates.
2. **Build branches**, cut from the pin, carrying the topic branches a driver leg needs. They
   exist to produce a `.so` and are never opened as MRs.

### Topic branches

| branch | contents | origin | MR? |
|---|---|---|---|
| `rm/nir-offset-wrap` | `0904`, the 32-bit IO offset wrap | this repository | yes: one commit, independent of everything else, the only clean candidate |
| `rm/freedreno-winnative` | mesh-shader emulation, wave32 subgroups, three A8xx hang fixes, DD shuffle broadcast | WinNative-Emu/Drivers, Droid-Deck/Drivers | only with those authors; the series is theirs |
| `rm/freedreno-a8xx-gen8` | the 11-commit gen8 stack, then A825/A850 entries, shared-mem and double-threadsize follow-ups | whitebelyash `turnip/gen8`, Banners | only with those authors; it is one series, not 11 MRs |
| `rm/freedreno-a710-720` | A710/A720/A722 device entries and the UBWC gralloc detection | Vauzi-17, Banners | coordinate with Vauzi-17; new-hardware enablement |
| `rm/mr46926-d32s8` | the D32S8 narrow fix | Mesa MR 46926 | no: it is already an MR, review there instead |
| `rm/android-ndk-r29` | `0902`, Bionic stub and NDK r29 build fixes | this repository | no: Android cross-build only, out of Mesa's scope |

Dependency order inside the A8xx work: `0001 -> 0002`, then `0003`, `0004`, `0005`, and the
shuffle fix after `0002` (`make_shuffle_mixed` builds on the half-subgroup change). The gen8
commits keep their own order; A825/A850/shared-mem/double-threadsize go after them because they
edit the same device table. `0904` depends on nothing.

### Build branches

| branch | base | what it is |
|---|---|---|
| `rm/android-standard` | `cad5ef5` | Standard leg: topic `rm/android-ndk-r29` only |
| `rm/android-a8xx` | `cad5ef5` | A8xx leg: NDK + winnative + gen8 |
| `rm/android-710-720` | `cad5ef5` | 710/720 leg: NDK + A710/A720 |
| `rm/android-aio` | `cad5ef5` | AIO leg: NDK + winnative + gen8 + A710/A720 + D32S8 |

Each build branch is the exact tree a leg was built from; record its `git rev-parse HEAD` and
`git diff cad5ef5..HEAD | sha256sum` next to the artefact. That replaces "the patch list
probably applies" with "this is the tree".

## Commands

```sh
git clone git@ssh.gitlab.freedesktop.org:rusmitkov/mesa.git
cd mesa
git remote add upstream https://gitlab.freedesktop.org/mesa/mesa.git
git fetch upstream

# topic branch off the current upstream, not off the older fork main
git switch -c rm/nir-offset-wrap upstream/main
# ... commits ...
git push -u origin rm/nir-offset-wrap

# build branch off the pin; the topic commits are cherry-picked or rebased onto it
git switch -c rm/android-aio cad5ef5553b
git rebase --onto rm/android-aio cad5ef5553b rm/freedreno-a8xx   # or cherry-pick the range
```

Keep the fork in sync before cutting a branch: `git fetch upstream && git switch main &&
git merge --ff-only upstream/main && git push origin main`.

For an MR: title prefixed with the module, target `main` for a topic branch, target the
dependency branch for a stacked series and say so in the description, and tick *Allow commits
from members who can merge to the target branch*. Draft it until the device run exists.

## What the build branches do not fix

`0902` and the Android gralloc/WSI work stay out of Mesa's tree. The Android cross build is this
repository's problem (`docs/build.md`); a branch on the Mesa fork is for code that can be
reviewed upstream, not for a Bionic workaround or a leg's patch composition.
