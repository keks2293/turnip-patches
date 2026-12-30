# Outgoing patches

Patches written here **for another project** and sent by the user. No recipe in this
repo applies them, and no release carries them; they are kept so the text that was
sent, the commit it was cut against, and the artifact it was measured with stay
findable after the clone they were built in is gone.

An entry names the project, the base commit, and the record of the measurement made
with the build. The build itself is not a Turnip artifact and does not live in
`out/` under a `p<level>` name.

## gpu-ratemeter: `-secondary`

- file: `0001-vulkan-add-a-secondary-option.patch`
- project: https://gitlab.freedesktop.org/mesa/gpu-ratemeter
- base: upstream `main` at `af00e6353bdd74468da468883c40c2e952f96780`
- clone: `/tmp/opencode/gpu-ratemeter`, branch `secondary-cmdbufs`, commit `88c739b`
- build: `out/ratemeter-sec/gpu-ratemeter`, sha256 starting `8881e0d1fabc30d9`, built by
  the recipe of `docs/gpu-ratemeter.md` ("Build") with the output directory changed to
  `out/ratemeter-sec`; the untouched upstream build stays at `out/ratemeter/`
- what it is: every job is recorded into a secondary command buffer and executed by the
  primary one, so a run with `-secondary` differs from a run without it only in the
  structure of the recording
- why: Turnip until 0091 never read the autotune batch of an executed secondary, so a
  render pass recorded in one answered from an empty sample counter
  (`patches/0091-turnip-secondary-cb-autotune-batch.patch`). Nothing in gpu-ratemeter
  recorded a secondary, so the tool could not see that class of bug at all
  (`grep -rn vkCmdExecuteCommands src` in the base hits only the generated glad
  dispatch table, and Zink has no call to it either)
- measurement: `results/ratemeter-secondary-cmdbufs.log`, driver side run by
  `scripts/run-ratemeter-sec-matrix.sh`
