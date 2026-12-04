/*
 * Host-side enumeration of the UBWC format-list gate, before and after patch
 * 0064, for the two a7xx property sets.  It runs on the host: it needs no
 * driver, no device and no GPU, only the compat table the driver itself uses
 * (src/freedreno/common/freedreno_ubwc.h).
 *
 * The point is the gen3 question.  A740 is gen2, so nothing measured on the
 * device can say what 0064 does to A750; and the gate it changes sits in front
 * of the gen3 branch that keeps tiles and sets MUTABLEEN.  This program answers
 * that statically: for every format in the table and a set of formats outside
 * it, it computes the answer the old predicate gave (list members compared with
 * each other, one-member list short-circuited to true) and the answer the new
 * one gives ({base} U list, members equal to the base skipped), for both
 * property sets, and prints where they differ.
 *
 * Build and run (the include flags are what freedreno_ubwc.h needs; /build is a
 * configured Mesa build directory, used only for the generated u_format_gen.h):
 *
 *   podman run --rm \
 *     -v /var/home/armada/opencode/mesa27-p64:/src:Z \
 *     -v /var/home/armada/opencode/turnip-patches/tests:/work:z \
 *     -v /tmp/opencode/mesa-p65-build-a/build:/build:z \
 *     localhost/mesa-build-fedora44-wsi-glslang-vulkan \
 *     bash -c 'cd /src && gcc -O1 -DHAVE_ENDIAN_H=1 -I. -Iinclude -Isrc \
 *         -Isrc/gallium/include -Isrc/freedreno/common -I/build -I/build/src \
 *         -o /work/host-format-list-gate-table /work/host-format-list-gate-table.c'
 *
 * The two predicate bodies are copied from the driver: old from
 * 27.0.0-devel-p64 (adb5358d556 + the p64 stack), new from
 * release-27.0.0-p65.  If either changes, this file has to be updated with it.
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "freedreno_dev_info.h"
#include "freedreno_ubwc.h"

/* Old predicate, as shipped in p64. */
static bool
gate_old(const struct fd_dev_info *info, const enum pipe_format *list,
         unsigned n)
{
   if (n == 0)
      return false;
   if (n == 1)
      return true;

   enum fd6_ubwc_compat_type type = fd6_ubwc_compat_mode(info, list[0]);
   if (type == FD6_UBWC_UNKNOWN_COMPAT)
      return false;

   for (unsigned i = 1; i < n; i++) {
      if (fd6_ubwc_compat_mode(info, list[i]) != type)
         return false;
   }
   return true;
}

/* New predicate, patch 0064. */
static bool
gate_new(const struct fd_dev_info *info, enum pipe_format base,
         const enum pipe_format *list, unsigned n)
{
   if (n == 0)
      return false;

   enum fd6_ubwc_compat_type type = fd6_ubwc_compat_mode(info, base);

   for (unsigned i = 0; i < n; i++) {
      if (list[i] == base)
         continue;
      if (type == FD6_UBWC_UNKNOWN_COMPAT ||
          fd6_ubwc_compat_mode(info, list[i]) != type)
         return false;
   }
   return true;
}

/* The domain: every format fd6_ubwc_compat_mode() names, plus formats it does
 * not (which answer FD6_UBWC_UNKNOWN_COMPAT), plus NV12 and a depth format
 * because those two reach the same gate from tu_image_init().
 */
static const struct {
   enum pipe_format fmt;
   const char *name;
} FORMATS[] = {
   { PIPE_FORMAT_R8_UNORM, "R8_UNORM" },
   { PIPE_FORMAT_R8_UINT, "R8_UINT" },
   { PIPE_FORMAT_R8G8_UNORM, "R8G8_UNORM" },
   { PIPE_FORMAT_R8G8_SRGB, "R8G8_SRGB" },
   { PIPE_FORMAT_R8G8_SNORM, "R8G8_SNORM" },
   { PIPE_FORMAT_R8G8_UINT, "R8G8_UINT" },
   { PIPE_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM" },
   { PIPE_FORMAT_R8G8B8A8_SRGB, "R8G8B8A8_SRGB" },
   { PIPE_FORMAT_R8G8B8A8_SNORM, "R8G8B8A8_SNORM" },
   { PIPE_FORMAT_R8G8B8A8_UINT, "R8G8B8A8_UINT" },
   { PIPE_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM" },
   { PIPE_FORMAT_B8G8R8A8_SRGB, "B8G8R8A8_SRGB" },
   { PIPE_FORMAT_B8G8R8A8_SNORM, "B8G8R8A8_SNORM" },
   { PIPE_FORMAT_B8G8R8A8_UINT, "B8G8R8A8_UINT" },
   { PIPE_FORMAT_B5G6R5_UNORM, "B5G6R5_UNORM" },
   { PIPE_FORMAT_A1R5G5B5_UNORM, "A1R5G5B5_UNORM" },
   { PIPE_FORMAT_R16_UNORM, "R16_UNORM" },
   { PIPE_FORMAT_R16_UINT, "R16_UINT" },
   { PIPE_FORMAT_R16_FLOAT, "R16_FLOAT" },
   { PIPE_FORMAT_R16G16_UNORM, "R16G16_UNORM" },
   { PIPE_FORMAT_R16G16_UINT, "R16G16_UINT" },
   { PIPE_FORMAT_R16G16_FLOAT, "R16G16_FLOAT" },
   { PIPE_FORMAT_R16G16B16A16_UNORM, "R16G16B16A16_UNORM" },
   { PIPE_FORMAT_R16G16B16A16_UINT, "R16G16B16A16_UINT" },
   { PIPE_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT" },
   { PIPE_FORMAT_R32_UINT, "R32_UINT" },
   { PIPE_FORMAT_R32_SINT, "R32_SINT" },
   { PIPE_FORMAT_R32_FLOAT, "R32_FLOAT" },
   { PIPE_FORMAT_R32G32_UINT, "R32G32_UINT" },
   { PIPE_FORMAT_R32G32_FLOAT, "R32G32_FLOAT" },
   { PIPE_FORMAT_R32G32B32A32_UINT, "R32G32B32A32_UINT" },
   { PIPE_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT" },
   { PIPE_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM" },
   { PIPE_FORMAT_R10G10B10A2_UINT, "R10G10B10A2_UINT" },
   { PIPE_FORMAT_Z24_UNORM_S8_UINT, "Z24_UNORM_S8_UINT" },
   { PIPE_FORMAT_Z32_FLOAT, "Z32_FLOAT" },
   { PIPE_FORMAT_G8_B8R8_420_UNORM, "G8_B8R8_420_UNORM (NV12)" },
};
#define N_FORMATS ((unsigned) (sizeof(FORMATS) / sizeof(FORMATS[0])))

static const char *
name_of(enum pipe_format fmt)
{
   for (unsigned i = 0; i < N_FORMATS; i++)
      if (FORMATS[i].fmt == fmt)
         return FORMATS[i].name;
   return "?";
}

static const char *
compat_name(enum fd6_ubwc_compat_type t)
{
   switch (t) {
   case FD6_UBWC_UNKNOWN_COMPAT: return "UNKNOWN";
   case FD6_UBWC_R8G8_UNORM: return "R8G8_UNORM";
   case FD6_UBWC_R8G8_INT: return "R8G8_INT";
   case FD6_UBWC_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
   case FD6_UBWC_R8G8B8A8_INT: return "R8G8B8A8_INT";
   case FD6_UBWC_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
   case FD6_UBWC_B8G8R8A8_INT: return "B8G8R8A8_INT";
   case FD6_UBWC_R16G16_UNORM: return "R16G16_UNORM";
   case FD6_UBWC_R16G16_INT: return "R16G16_INT";
   case FD6_UBWC_R16G16B16A16_UNORM: return "R16G16B16A16_UNORM";
   case FD6_UBWC_R16G16B16A16_INT: return "R16G16B16A16_INT";
   case FD6_UBWC_R32_INT: return "R32_INT";
   case FD6_UBWC_R32G32_INT: return "R32G32_INT";
   case FD6_UBWC_R32G32B32A32_INT: return "R32G32B32A32_INT";
   case FD6_UBWC_R32_FLOAT: return "R32_FLOAT";
   case FD6_UBWC_R16_INT: return "R16_INT";
   case FD6_UBWC_A2B10G10R10_INT: return "A2B10G10R10_INT";
   default: return "?";
   }
}

static void
report(const char *part, const struct fd_dev_info *info)
{
   unsigned n1 = 0, diff1 = 0, n2 = 0, diff2 = 0;

   printf("\n== %s: compat types of the domain\n", part);
   for (unsigned b = 0; b < N_FORMATS; b++) {
      printf("   %-26s %s\n", FORMATS[b].name,
             compat_name(fd6_ubwc_compat_mode(info, FORMATS[b].fmt)));
   }

   /* One-member lists: the old predicate returned true for every one of them
    * before looking at anything, so the change is "true vs the table".  Listing
    * them by compat-type pair keeps the report readable; the count is the point.
    */
   printf("\n== %s: one-member lists where 0064 changes the answer\n", part);
   printf("   (the old answer was always true here; rows are grouped by the\n"
          "    compat type of the base and of the member)\n");
   unsigned n_pairs = 0;
   const char *pairs[512][2];
   unsigned pair_count[512];
   for (unsigned b = 0; b < N_FORMATS; b++) {
      for (unsigned m = 0; m < N_FORMATS; m++) {
         enum pipe_format list[1] = { FORMATS[m].fmt };
         bool o = gate_old(info, list, 1);
         bool nw = gate_new(info, FORMATS[b].fmt, list, 1);
         n1++;
         if (o == nw)
            continue;
         diff1++;

         const char *key[2] = { compat_name(fd6_ubwc_compat_mode(info, FORMATS[b].fmt)),
                                compat_name(fd6_ubwc_compat_mode(info, FORMATS[m].fmt)) };
         unsigned k = 0;
         for (; k < n_pairs; k++)
            if (!strcmp(pairs[k][0], key[0]) && !strcmp(pairs[k][1], key[1]))
               break;
         if (k == n_pairs) {
            pairs[k][0] = key[0];
            pairs[k][1] = key[1];
            pair_count[k] = 0;
            n_pairs++;
         }
         pair_count[k]++;
      }
   }
   for (unsigned k = 0; k < n_pairs; k++)
      printf("   base %-22s member %-22s  %3u pairs   true -> false\n",
             pairs[k][0], pairs[k][1], pair_count[k]);
   printf("   %u of %u one-member lists change\n", diff1, n1);
   printf("   the two pairs the device probe measures:\n");
   for (unsigned p = 0; p < 2; p++) {
      enum pipe_format base = p ? PIPE_FORMAT_R16_UNORM : PIPE_FORMAT_R8G8_UNORM;
      enum pipe_format memb = p ? PIPE_FORMAT_R8G8_UNORM : PIPE_FORMAT_R16_UNORM;
      enum pipe_format list[1] = { memb };
      printf("      %-14s + { %-14s }  old %d -> new %d\n", name_of(base),
             name_of(memb), gate_old(info, list, 1), gate_new(info, base, list, 1));
   }

   /* Two-member lists: the old predicate anchored on pViewFormats[0], the new
    * one on the base, so a list whose members agree with each other and not
    * with the base is the other family of changes.
    */
   for (unsigned b = 0; b < N_FORMATS; b++)
      for (unsigned i = 0; i < N_FORMATS; i++)
         for (unsigned j = 0; j < N_FORMATS; j++) {
            enum pipe_format list[2] = { FORMATS[i].fmt, FORMATS[j].fmt };
            bool o = gate_old(info, list, 2);
            bool nw = gate_new(info, FORMATS[b].fmt, list, 2);
            n2++;
            if (o != nw)
               diff2++;
         }
   printf("   %u of %u two-member lists change\n", diff2, n2);

   /* The two directions, counted separately: more conservative (true -> false)
    * and less conservative (false -> true).  The second one must never happen.
    */
   unsigned to_false = 0, to_true = 0;
   for (unsigned b = 0; b < N_FORMATS; b++) {
      for (unsigned i = 0; i < N_FORMATS; i++)
         for (unsigned j = 0; j < N_FORMATS; j++) {
            enum pipe_format list[2] = { FORMATS[i].fmt, FORMATS[j].fmt };
            bool o = gate_old(info, list, 2);
            bool nw = gate_new(info, FORMATS[b].fmt, list, 2);
            if (o && !nw)
               to_false++;
            if (!o && nw) {
               to_true++;
               printf("   becomes compatible: %-24s + { %-24s , %-24s }\n",
                      FORMATS[b].name, FORMATS[i].name, FORMATS[j].name);
            }
         }
   }
   for (unsigned b = 0; b < N_FORMATS; b++) {
      for (unsigned m = 0; m < N_FORMATS; m++) {
         enum pipe_format list[1] = { FORMATS[m].fmt };
         bool o = gate_old(info, list, 1);
         bool nw = gate_new(info, FORMATS[b].fmt, list, 1);
         if (o && !nw)
            to_false++;
         if (!o && nw)
            to_true++;
      }
   }
   printf("   direction: %u lists become incompatible, %u become compatible\n",
          to_false, to_true);

   /* A list that names only the base is the case the fix must not damage. */
   unsigned self_bad = 0;
   for (unsigned b = 0; b < N_FORMATS; b++) {
      enum pipe_format list[1] = { FORMATS[b].fmt };
      if (!gate_new(info, FORMATS[b].fmt, list, 1))
         self_bad++;
   }
   printf("   self-lists that lose the gate: %u of %u\n", self_bad, N_FORMATS);
}

int
main(void)
{
   /* a7xx_gen2 (A740): ubwc_unorm_snorm_int_compatible, no format-independent
    * storage.  The gate is the whole decision here.
    */
   struct fd_dev_info gen2 = { 0 };
   gen2.props.ubwc_unorm_snorm_int_compatible = true;
   gen2.props.ubwc_all_formats_compatible = false;

   /* a7xx_gen3 (A750): both set.  Here the gate only decides which lists reach
    * the tiles-kept + MUTABLEEN branch.
    */
   struct fd_dev_info gen3 = { 0 };
   gen3.props.ubwc_unorm_snorm_int_compatible = true;
   gen3.props.ubwc_all_formats_compatible = true;

   printf("domain: %u formats\n", (unsigned) N_FORMATS);
   report("gen2 (A740)", &gen2);
   report("gen3 (A750)", &gen3);
   return 0;
}
