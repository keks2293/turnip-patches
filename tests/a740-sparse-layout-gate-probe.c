/*
 * Sparse residency vs. the computed layout: gate probe for Adreno A740
 * (a7xx gen2).
 *
 * Question: does a VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT image get what the
 * format query promised it, and does the layout code ever hand the sparse
 * machinery a TILE6_LINEAR image?  The sparse bookkeeping (granularity, mip
 * tail offset and size) addresses the tiled layout, so a linear sparse image
 * silently reads and writes the wrong places instead of failing, and a refused
 * create for a combination the query called supported is the other way the same
 * disagreement shows up (docs/a740-code-audit-2026-12-01.md, S-1/S-2/S-5).
 *
 * fd6_layout.c falls back to TILE6_LINEAR for a non-depth/stencil image whose
 * width0 is below fdl_linear_fallback_threshold_texels(); on a7xx_base that is
 * FDL_LINEAR_FALLBACK_THRESHOLD (16) * blockwidth, i.e. 16 texels for a 1x1
 * format such as RGBA8 and 64 texels for a 4x4-block compressed format.  Three
 * driver states are separable here:
 *
 *   - base: the format query refuses every sparse combination, so every case
 *     below shows a sparse-query mismatch;
 *   - query fixed, create refuses a linear layout: the below-threshold cases
 *     are refused although the query called them supported, which is the
 *     mismatch dEQP-VK.sparse_resources.* then reports as a hard failure;
 *   - query fixed and linear sparse images handled (the fd6_layout.c and
 *     tu_fill_sparse_image_memory_reqs() changes): the query and the create
 *     agree on every case, and narrow, demoted or application-linear sparse
 *     levels go to the sparse mip tail with a non-standard block size instead
 *     of being bound block by block over a linear layout.
 *
 * Per case the probe prints:
 *   plain  - vkGetPhysicalDeviceImageFormatProperties2 without the sparse flags
 *            (proves the format and extent are supported at all, so that a
 *            refusal below cannot be a vacuous pass)
 *   sparse - the same query with the sparse flags
 *   create - vkCreateImage
 *   imgreq - vkGetImageMemoryRequirements size, when the create succeeded
 * plus EXPECT-OK / EXPECT-MISMATCH against what a correct driver must do.
 *
 * vkGetDeviceImageMemoryRequirements is deliberately not used: on this host the
 * loader (1.4.341) returns a trampoline for it from vkGetInstanceProcAddr and
 * NULL from vkGetDeviceProcAddr, and calling it segfaults with every ICD tried,
 * llvmpipe included, so it cannot be a gate here.
 *
 * The last block is a functional check on a valid sparse image (granule bound,
 * filled from the CPU, read back through vkCmdCopyImageToBuffer), so a change
 * that breaks the working path is caught here too.
 *
 * No performance numbers: support and data correctness only.
 *
 * Build (the device has no compiler; use a container):
 *   podman run --rm -v "$REPO/tests":/work:Z -v "$WORK":/out:Z fedora:44 bash -c \
 *     "dnf -y install gcc vulkan-headers vulkan-loader-devel && \
 *      gcc -O2 -Wall -o /out/a740-sparse-layout-gate-probe \
 *          /work/a740-sparse-layout-gate-probe.c -lvulkan"
 * Run:
 *   VK_DRIVER_FILES=<icd> ./a740-sparse-layout-gate-probe
 * Exit code is 0 only when every expectation holds.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                             \
   do {                                                                      \
      VkResult r_ = (x);                                                     \
      if (r_ != VK_SUCCESS) {                                                \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,   \
                 (int) r_);                                                  \
         exit(2);                                                            \
      }                                                                      \
   } while (0)

struct sample {
   const char *tag;
   VkFormat format;
   uint32_t width;
   uint32_t height;
   VkImageTiling tiling;
   /* Query and create have to agree with each other and with the advertised
    * sparseResidencyImage2D feature.  VkPhysicalDeviceImageFormatInfo2 carries
    * no extent, so the query cannot know the linear fallback threshold; that is
    * exactly why the layout code puts a sparse image that ends up linear whole
    * into the sparse mip tail instead.
    */
   bool expect_sparse_query_ok;
   bool expect_create_ok;
   const char *why;
};

static const char *
vkres(VkResult r)
{
   switch (r) {
   case VK_SUCCESS:
      return "SUCCESS";
   case VK_ERROR_FORMAT_NOT_SUPPORTED:
      return "FMT_NOT_SUPPORTED";
   case VK_ERROR_FEATURE_NOT_PRESENT:
      return "FEAT_NOT_PRESENT";
   default:
      return "OTHER";
   }
}

static bool
is_refused(VkResult r)
{
   return r == VK_ERROR_FORMAT_NOT_SUPPORTED ||
          r == VK_ERROR_FEATURE_NOT_PRESENT;
}

static VkImageCreateInfo
make_create_info(const struct sample *s, bool sparse)
{
   VkImageCreateInfo ii = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = s->format,
      .extent = { s->width, s->height, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = s->tiling,
      .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   if (s->tiling == VK_IMAGE_TILING_LINEAR)
      ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   if (sparse) {
      ii.flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                 VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                 VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
   }
   return ii;
}

static VkResult
query_format(VkPhysicalDevice pd, const VkImageCreateInfo *ii)
{
   VkImageFormatProperties2 ofp = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
   };
   VkPhysicalDeviceImageFormatInfo2 ifi = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = ii->format,
      .type = ii->imageType,
      .tiling = ii->tiling,
      .usage = ii->usage,
      .flags = ii->flags,
   };
   return vkGetPhysicalDeviceImageFormatProperties2(pd, &ifi, &ofp);
}

int
main(void)
{
   /* A crash must not cost the output of the cases that already ran. */
   setvbuf(stdout, NULL, _IONBF, 0);

   static const struct sample samples[] = {
      { "RGBA8_8x8", VK_FORMAT_R8G8B8A8_UNORM, 8, 8, VK_IMAGE_TILING_OPTIMAL,
        true, true,
        "width0 8 < 16 texels: a sparse image keeps its tiles, the narrow "
        "level lands in the mip tail" },
      { "RGBA8_15x15", VK_FORMAT_R8G8B8A8_UNORM, 15, 15,
        VK_IMAGE_TILING_OPTIMAL, true, true, "width0 15 < 16, same class" },
      { "RGBA8_8x64", VK_FORMAT_R8G8B8A8_UNORM, 8, 64,
        VK_IMAGE_TILING_OPTIMAL, true, true,
        "width0 8 < 16, height alone is large enough" },
      { "BGRA8_8x8", VK_FORMAT_B8G8R8A8_UNORM, 8, 8, VK_IMAGE_TILING_OPTIMAL,
        true, true, "same class, second 32-bit format" },
      { "R8_8x8", VK_FORMAT_R8_UNORM, 8, 8, VK_IMAGE_TILING_OPTIMAL,
        true, true, "cpp=1: threshold is 16 texels here too" },
      { "BC1_32x32", VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 32, 32,
        VK_IMAGE_TILING_OPTIMAL, true, true,
        "blockwidth 4 -> threshold 64 texels, width0 32 < 64" },
      { "RGBA8_16x16", VK_FORMAT_R8G8B8A8_UNORM, 16, 16,
        VK_IMAGE_TILING_OPTIMAL, true, true,
        "width0 16 == threshold -> was tiled before too" },
      { "RGBA8_128x128", VK_FORMAT_R8G8B8A8_UNORM, 128, 128,
        VK_IMAGE_TILING_OPTIMAL, true, true, "control, plain tiled" },
      { "D32S8_8x8", VK_FORMAT_D32_SFLOAT_S8_UINT, 8, 8,
        VK_IMAGE_TILING_OPTIMAL, true, true,
        "depth/stencil never falls back: linear D/S is not supported by HW" },
      { "BC1_64x64", VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 64, 64,
        VK_IMAGE_TILING_OPTIMAL, true, true,
        "width0 64 == threshold -> stays tiled" },
      { "RGBA8_linear_tiling", VK_FORMAT_R8G8B8A8_UNORM, 64, 64,
        VK_IMAGE_TILING_LINEAR, false, true,
        "sparse residency with LINEAR tiling is invalid application usage "
        "(VUID-VkImageCreateInfo-tiling-04121) and the format query refuses it, "
        "but a create refusal is not a legal VkResult for vkCreateImage: a create "
        "that arrives anyway must work, with the whole image in the sparse mip "
        "tail and a non-standard block size" },
   };

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-sparse-layout-gate-probe",
      .apiVersion = VK_API_VERSION_1_2,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(
         &(VkInstanceCreateInfo){
            .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .pApplicationInfo = &ai },
         NULL, &inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, NULL));
   if (!nd)
      return 2;
   VkPhysicalDevice pd;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, &pd));

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("device: %s (chip_id 0x%08x)\n", props.deviceName, props.deviceID);

   VkPhysicalDeviceFeatures2 avail = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
   };
   vkGetPhysicalDeviceFeatures2(pd, &avail);
   printf("features: sparseBinding=%u sparseResidencyImage2D=%u "
          "sparseResidencyAliased=%u\n", avail.features.sparseBinding,
          avail.features.sparseResidencyImage2D,
          avail.features.sparseResidencyAliased);

   VkPhysicalDeviceFeatures feats = avail.features;
   feats.sparseBinding = VK_TRUE;
   feats.sparseResidencyImage2D = VK_TRUE;
   feats.sparseResidencyAliased = VK_TRUE;
   float prio = 1.0f;
   VkDeviceQueueCreateInfo dq = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd,
         &(VkDeviceCreateInfo){
            .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            .queueCreateInfoCount = 1,
            .pQueueCreateInfos = &dq,
            .pEnabledFeatures = &feats },
         NULL, &dev));
   VkQueue q;
   vkGetDeviceQueue(dev, 0, 0, &q);

   printf("\n%-22s %-18s %-18s %-18s %11s %s\n", "case", "plain query",
          "sparse query", "create", "imgreq", "verdict");

   int mismatches = 0;

   for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
      const struct sample *s = &samples[i];

      VkImageCreateInfo plain = make_create_info(s, false);
      VkImageCreateInfo sparse = make_create_info(s, true);
      VkResult r_plain = query_format(pd, &plain);
      VkResult r_sparse = query_format(pd, &sparse);

      VkImage img = VK_NULL_HANDLE;
      VkResult rc = vkCreateImage(dev, &sparse, NULL, &img);

      VkMemoryRequirements mr = { 0 };
      if (rc == VK_SUCCESS)
         vkGetImageMemoryRequirements(dev, img, &mr);

      bool query_ok = s->expect_sparse_query_ok ? (r_sparse == VK_SUCCESS)
                                                : is_refused(r_sparse);
      bool create_ok = s->expect_create_ok ? (rc == VK_SUCCESS) : is_refused(rc);
      bool ok = query_ok && create_ok;
      if (!ok)
         mismatches++;

      printf("%-22s %-18s %-18s %-18s %11llu %s\n", s->tag,
             vkres(r_plain), vkres(r_sparse), vkres(rc),
             (unsigned long long) mr.size,
             ok ? "EXPECT-OK"
                : (query_ok ? "EXPECT-MISMATCH(create)"
                            : "EXPECT-MISMATCH(query)"));
      printf("%-22s   why: %s\n", "", s->why);

      if (rc == VK_SUCCESS)
         vkDestroyImage(dev, img, NULL);
   }

   /* Functional check: a 128x128 RGBA8 sparse image, one granule bound, filled
    * on the CPU, read back.  128x128 is used because it is the smallest size
    * whose level 0 is not already the sparse mip tail for a 32-bit format, so
    * a partial bind is legal here.
    */
   printf("\n=== functional: 128x128 RGBA8 sparse bind/fill/readback ===\n");
   const uint32_t W = 128, H = 128;
   const uint64_t granule = 65536; /* the fd6 sparse block size */
   const uint8_t fill = 0x37;

   VkImageCreateInfo fii = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
               VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage img = VK_NULL_HANDLE;
   VkResult rc = vkCreateImage(dev, &fii, NULL, &img);
   printf("create 128x128 sparse: %s\n", vkres(rc));
   if (rc != VK_SUCCESS) {
      mismatches++;
   } else {
      uint32_t sc = 0;
      vkGetImageSparseMemoryRequirements(dev, img, &sc, NULL);
      VkSparseImageMemoryRequirements sm[4] = {};
      if (sc > 4)
         sc = 4;
      vkGetImageSparseMemoryRequirements(dev, img, &sc, sm);
      VkExtent3D gran = sm[0].formatProperties.imageGranularity;
      printf("granularity %ux%ux%u  mipTailFirstLod=%u mipTailSize=0x%llx\n",
             gran.width, gran.height, gran.depth, sm[0].imageMipTailFirstLod,
             (unsigned long long) sm[0].imageMipTailSize);
      if (sm[0].imageMipTailSize != 0) {
         printf("NOTE: level 0 is in the mip tail, partial bind not legal here\n");
         vkDestroyImage(dev, img, NULL);
         mismatches++;
      } else {
         VkPhysicalDeviceMemoryProperties2 mp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
         };
         vkGetPhysicalDeviceMemoryProperties2(pd, &mp);
         uint32_t mt = 0;
         for (; mt < mp.memoryProperties.memoryTypeCount; mt++) {
            if (mp.memoryProperties.memoryTypes[mt].propertyFlags &
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
               break;
         }
         if (mt == mp.memoryProperties.memoryTypeCount) {
            fprintf(stderr, "FATAL no host-visible memory type\n");
            return 2;
         }

         VkDeviceMemory imem, bmem;
         CHECK(vkAllocateMemory(dev,
               &(VkMemoryAllocateInfo){
                  .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                  .allocationSize = granule,
                  .memoryTypeIndex = mt },
               NULL, &imem));
         CHECK(vkAllocateMemory(dev,
               &(VkMemoryAllocateInfo){
                  .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                  .allocationSize = (VkDeviceSize) W * H * 4,
                  .memoryTypeIndex = mt },
               NULL, &bmem));

         void *map = NULL;
         CHECK(vkMapMemory(dev, imem, 0, granule, 0, &map));
         memset(map, fill, (size_t) granule);
         vkUnmapMemory(dev, imem);

         VkSparseImageMemoryBind bind = {
            .subresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 },
            .offset = { 0, 0, 0 },
            .extent = gran,
            .memory = imem,
            .memoryOffset = 0,
         };
         VkSparseImageMemoryBindInfo binfo = {
            .image = img,
            .bindCount = 1,
            .pBinds = &bind,
         };
         CHECK(vkQueueBindSparse(q, 1,
               &(VkBindSparseInfo){
                  .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                  .imageBindCount = 1,
                  .pImageBinds = &binfo },
               NULL));
         CHECK(vkQueueWaitIdle(q));
         printf("vkQueueBindSparse(%ux%u): SUCCESS\n", gran.width, gran.height);

         VkBuffer buf;
         CHECK(vkCreateBuffer(dev,
               &(VkBufferCreateInfo){
                  .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                  .size = (VkDeviceSize) W * H * 4,
                  .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT },
               NULL, &buf));
         CHECK(vkBindBufferMemory(dev, buf, bmem, 0));

         VkCommandPool pool;
         CHECK(vkCreateCommandPool(dev,
               &(VkCommandPoolCreateInfo){
                  .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                  .queueFamilyIndex = 0 },
               NULL, &pool));
         VkCommandBuffer cb;
         CHECK(vkAllocateCommandBuffers(dev,
               &(VkCommandBufferAllocateInfo){
                  .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                  .commandPool = pool,
                  .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                  .commandBufferCount = 1 },
               &cb));
         CHECK(vkBeginCommandBuffer(cb,
               &(VkCommandBufferBeginInfo){
                  .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                  .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }));
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
            &(VkImageMemoryBarrier){
               .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
               .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
               .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               .image = img,
               .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } });
         vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            buf, 1,
            &(VkBufferImageCopy){
               .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
               .imageExtent = { W, H, 1 } });
         CHECK(vkEndCommandBuffer(cb));
         CHECK(vkQueueSubmit(q, 1,
               &(VkSubmitInfo){
                  .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                  .commandBufferCount = 1,
                  .pCommandBuffers = &cb },
               NULL));
         CHECK(vkQueueWaitIdle(q));

         const uint8_t *rb = NULL;
         CHECK(vkMapMemory(dev, bmem, 0, (VkDeviceSize) W * H * 4, 0,
              (void **) &rb));
         unsigned bad = 0, first_bad = 0;
         for (unsigned px = 0; px < W * H; px++) {
            bool ok_px = rb[px * 4 + 0] == fill && rb[px * 4 + 1] == fill &&
                         rb[px * 4 + 2] == fill && rb[px * 4 + 3] == fill;
            if (!ok_px) {
               if (!bad)
                  first_bad = px;
               bad++;
            }
         }
         vkUnmapMemory(dev, bmem);
         printf("readback: %s (%u/%u texels wrong, first %u)\n",
                bad ? "FAIL" : "EXACT", bad, W * H, first_bad);
         if (bad)
            mismatches++;

         vkDestroyBuffer(dev, buf, NULL);
         vkDestroyImage(dev, img, NULL);
         vkFreeMemory(dev, bmem, NULL);
         vkFreeMemory(dev, imem, NULL);
      }
   }

   printf("\n%s: %d expectation mismatch(es)\n",
          mismatches ? "PROBE-FAIL" : "PROBE-PASS", mismatches);

   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return mismatches ? 1 : 0;
}
