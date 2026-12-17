# a740 mesh shaders — no hardware support (2026-12-17)

## Conclusion

Adreno 740 (a7xx gen2, FD740) has **no hardware `VK_EXT_mesh_shader`
support**, and no open path to one. Native task/mesh shaders are not
implementable for this chip. The `rm/tu-mesh-shaders` branch (created from
`upstream/main` `f44daa52b38`, zero commits) was dropped and deleted.

## Evidence

1. **Turnip does not expose the extension.** `vulkaninfo` on the a740 build
   lists 223 extensions, none of them `VK_EXT_mesh_shader` (backlog P3,
   barycentric row, `docs/a740-driver-optimization-backlog.md`). Upstream
   `src/freedreno/`
   carries zero task/mesh support: no Vulkan feature, no ir3 lowering, and no
   mesh CP/SP registers or packets in the register database.

2. **Qualcomm's own driver does not expose it either.** Field report from a
   real Adreno 740 device (AYN Thor, QCS8550, Android 13),
   `P1R4N351/oot-android` issue #2:

   > "Adreno 740 lacks hardware `VK_EXT_mesh_shader` on both Qualcomm
   > 1.3.128 and Mesa Turnip `a740`."

   That port runs 20 task + 500 mesh shaders of a Switch 2 title through
   compute-mesh lowering (`vka_memu`) because neither driver offers hardware.

3. **No documented hardware interface.** Linux kernel gen7/gen8 register
   snapshots (`adreno_gen7_*_snapshot.h`), catalogs and `a8xx_gpu.c`: zero mesh
   registers. The only trace is MESH perf counters —
   `A7XX_PERF_CP_SQE_MESH_EXEC_CYCLES` (78) and
   `A7XX_PERF_PC_MESH_VS_WAVES`/`MESH_DRAWS`/`MESH_DEAD_DRAWS`/
   `MESH_MVIS_EN_DRAWS`/`MESH_DEAD_PRIM`/`MESH_LIVE_PRIM`/`MESH_PA_EN_PRIM`
   (40–46) in `a7xx_perfcntrs.xml`; `A8XX_PERF_CP_SQE_MESH_EXEC_CYCLES` (80),
   `PC_US_MESH_*` (16–21) and `PC_S_MESH_VS_WAVES` (86) in
   `a8xx_perfcntrs.xml`. A MESH block exists in silicon, but no CP packets,
   state registers or ISA for it have ever been dumped or exposed — by
   Qualcomm or anyone else. The counters watch a block that is not
   programmable through any known open interface.

## What was not verified

- No register dumps were taken from real 8xx hardware (no Snapdragon 8 Elite
  device on hand). It cannot be ruled out that Qualcomm hides a programmable
  mesh block behind the closed KMD/UMD, but there is no open path to it, and
  the 740 field report shows the stock driver does not use one.
- The MESH perf counters were not exercised on-device to see whether the block
  fires for any workload.

## License reality for an emulation fallback

Hardware mesh is out, so the only way to offer `VK_EXT_mesh_shader` on Adreno
is compute emulation. Both existing implementations are **GPL-3.0** and cannot
be copied into MIT Mesa:

- `WinNative-Emu/Drivers` — driver-side compute-ring emulation (GPL-3.0).
- `pavelgajdo/Hokkaido` #569/#642 — compute-mesh lowering, vendored as
  `vka_memu` in `P1R4N351/oot-android`. That repo is MIT overall, but
  `THIRD_PARTY_NOTICES.md` and the file SPDX headers mark `vka_memu.c/.h` as
  GPL-3.0-or-later (as are `InstEmitAmpereMesh.cs` from Ryujinx and `lsfg`
  from Eden). Reference-only.

MIT building blocks that do exist upstream: `nir_lower_task_shader` (Valve),
the `launch_mesh_workgroups` / `set_vertex_and_primitive_count` intrinsics,
and the vtn NIR shape for mesh/task stages. A future driver-side emulation
would have to be written from scratch against those, studying the two GPL
references for the algorithm without copying code.

## Decision

Drop native mesh for a740. If `VK_EXT_mesh_shader` is ever required:
(a) write an original MIT driver-side compute-mesh lowering for Turnip, or
(b) reverse-engineer 8xx hardware (needs a physical Snapdragon 8 Elite and
register dumps; no guaranteed outcome, and it does not help a740). Neither is
pursued now.