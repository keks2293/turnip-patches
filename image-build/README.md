# ArmadOS image build: how `patches/armada/` gets into the RPM

A reference copy of the recipe that builds the mesa package for the ArmadOS
image — nothing is run here, the files sit alongside so that this repository is
self-contained:

- `BASE.env` — the Mesa version pin (26.2.3) and the tarball's SHA256;
- `build.sh` — how the image patches are substituted into the RPM spec
  (`Patch9001–9003`) while building the image, and which form of `0002` the pin
  selects;
- the origin of each patch and its external sources — `../patches/PATCHES.md`.

The image patches are `../patches/armada/0001`, `0002` (two forms: the Mesa
26.x original and the Mesa 27 reduced form) and `0003`. They are the only
patches this recipe applies: 0004 and up are the driver stack, they are applied
to the source tree (`scripts/build-turnip.sh`) and they are what a Turnip
release carries — see `../docs/release.md`.

If the real builder keeps its own copy of these three files rather than reading
this directory, the two must be moved together: the version-aware `0002` pick
here is the behaviour the pin in `BASE.env` requires.
