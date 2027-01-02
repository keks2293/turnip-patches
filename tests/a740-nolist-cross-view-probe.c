/*
 * 0014 residual-risk probe: cross-view reads on a mutable image created
 * WITHOUT VkImageFormatListCreateInfo.
 *
 * 0014 keeps such an image tiled when every member of a conservative
 * compatibility class agrees on the texel block/swaps.  The content had only
 * been checked in the base format; this probe fills the image through its base
 * format (buffer->image) and reads it back through a *different* member of the
 * same format-compatibility class with a compute shader (texelFetch):
 *
 *   class 8-bit   R8_UINT            -> R8_SINT          (raw byte, both ways)
 *   class 64-bit  R32G32_UINT        -> R16G16B16A16_UINT (raw 8 bytes, both ways)
 *   compressed    BC1_RGBA_UNORM     -> BC1_RGBA_SRGB     (uniform blocks)
 *                 BC7_UNORM          -> BC7_SRGB          (mode-6 uniform blocks)
 *   control 32-bit R8G8B8A8_UNORM    -> R32_UINT          (expected linear)
 *
 * For the two tiled classes the sparse-create detector and memreq are printed
 * next to the readback; on a driver where the image is linear (stock) the
 * readback is the control.  Exit 0 when every run reads EXACT.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-nolist-cross-view-spv.h"

#define W 500
#define H 500

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static VkSampler sampler;
static VkDescriptorSetLayout layout1, layout2;
static VkPipelineLayout pl1, pl2;

#define CHK(x)                                                          \
   do {                                                                 \
      VkResult r_ = (x);                                                \
      if (r_ != VK_SUCCESS) {                                           \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,  \
                 #x, (int) r_);                                         \
         exit(2);                                                       \
      }                                                                 \
   } while (0)

static const char *
vkerr(VkResult r)
{
   switch (r) {
   case VK_SUCCESS: return "SUCCESS";
   case VK_ERROR_OUT_OF_HOST_MEMORY: return "OOM_HOST";
   case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "OOM_DEV";
   case VK_ERROR_FORMAT_NOT_SUPPORTED: return "FORMAT_NOT_SUPPORTED";
   case VK_ERROR_FEATURE_NOT_PRESENT: return "FEATURE_NOT_PRESENT";
   default: return "OTHER";
   }
}

static uint32_t
find_memory(uint32_t bits, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(phys, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "no memory type for flags 0x%x\n", (unsigned)want);
   exit(2);
}

static VkResult
create_image(VkFormat fmt, VkImageCreateFlags flags, VkImageTiling tiling,
             VkImageUsageFlags usage, uint32_t w, uint32_t h, VkImage *img)
{
   *img = VK_NULL_HANDLE;
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .flags = flags,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = {w, h, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = tiling,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   return vkCreateImage(device, &ici, NULL, img);
}

static VkDeviceMemory
alloc_image_mem(VkImage img, VkDeviceSize *size_out)
{
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, img, &req);
   if (size_out)
      *size_out = req.size;
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory(req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   VkDeviceMemory mem;
   CHK(vkAllocateMemory(device, &ai, NULL, &mem));
   CHK(vkBindImageMemory(device, img, mem, 0));
   return mem;
}

static VkBuffer
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkDeviceMemory *mem)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf;
   CHK(vkCreateBuffer(device, &bci, NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(device, buf, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory(req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   CHK(vkAllocateMemory(device, &ai, NULL, mem));
   CHK(vkBindBufferMemory(device, buf, *mem, 0));
   return buf;
}

static VkPipeline
make_pipeline(const uint32_t *code, size_t nwords, VkPipelineLayout layout)
{
   VkShaderModuleCreateInfo smci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = nwords * 4,
      .pCode = code,
   };
   VkShaderModule mod;
   CHK(vkCreateShaderModule(device, &smci, NULL, &mod));
   VkComputePipelineCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = mod,
                .pName = "main"},
      .layout = layout,
   };
   VkPipeline pipe;
   CHK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));
   vkDestroyShaderModule(device, mod, NULL);
   return pipe;
}

static void
begin_cb(VkCommandBuffer *cb)
{
   VkCommandBufferAllocateInfo cai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHK(vkAllocateCommandBuffers(device, &cai, cb));
   VkCommandBufferBeginInfo bbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHK(vkBeginCommandBuffer(*cb, &bbi));
}

static void
submit_cb(VkCommandBuffer cb)
{
   CHK(vkEndCommandBuffer(cb));
   VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                      .commandBufferCount = 1,
                      .pCommandBuffers = &cb};
   CHK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHK(vkQueueWaitIdle(queue));
   vkFreeCommandBuffers(device, pool, 1, &cb);
}

static void
barrier_to_transfer_dst(VkCommandBuffer cb, VkImage img)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                        &b);
}

static void
barrier_to_shader_read(VkCommandBuffer cb, VkImage img)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0,
                        NULL, 1, &b);
}

static void
pattern_fill(uint8_t *p, size_t n)
{
   for (size_t i = 0; i < n; i++)
      p[i] = (uint8_t)(0x31 + (i * 37 + (i >> 9)) % 0xce);
}

static int
view_supported(VkFormat fmt)
{
   VkFormatProperties fp;
   vkGetPhysicalDeviceFormatProperties(phys, fmt, &fp);
   return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

static const char *
format_name(VkFormat f)
{
   switch (f) {
   case VK_FORMAT_R8_UINT: return "R8_UINT";
   case VK_FORMAT_R8_SINT: return "R8_SINT";
   case VK_FORMAT_R32G32_UINT: return "R32G32_UINT";
   case VK_FORMAT_R16G16B16A16_UINT: return "R16G16B16A16_UINT";
   case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
   case VK_FORMAT_R32_UINT: return "R32_UINT";
   case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return "BC1_RGBA_UNORM";
   case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return "BC1_RGBA_SRGB";
   case VK_FORMAT_BC7_UNORM_BLOCK: return "BC7_UNORM";
   case VK_FORMAT_BC7_SRGB_BLOCK: return "BC7_SRGB";
   default: return "?";
   }
}

/* Layout detector: memreq of mutable no-list OPTIMAL vs LINEAR, and the
 * sparse+mutable+no-list create (a sparse image cannot be linear). */
static void
layout_report(VkFormat base, uint32_t w, uint32_t h, uint32_t bpt)
{
   VkImage lin = VK_NULL_HANDLE, opt = VK_NULL_HANDLE, nonmut = VK_NULL_HANDLE,
           sparse = VK_NULL_HANDLE;
   VkResult r_lin = create_image(base, 0, VK_IMAGE_TILING_LINEAR,
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT,
                                 w, h, &lin);
   VkResult r_opt = create_image(base, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                                 VK_IMAGE_TILING_OPTIMAL,
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT,
                                 w, h, &opt);
   VkResult r_nm = create_image(base, 0, VK_IMAGE_TILING_OPTIMAL,
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                   VK_IMAGE_USAGE_SAMPLED_BIT,
                                w, h, &nonmut);
   VkResult r_sp = create_image(base,
                                VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                   VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                                   VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT,
                                VK_IMAGE_TILING_OPTIMAL,
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                   VK_IMAGE_USAGE_SAMPLED_BIT,
                                w, h, &sparse);
   VkDeviceSize ls = 0, os = 0, ns = 0;
   if (r_lin == VK_SUCCESS) {
      VkMemoryRequirements mr;
      vkGetImageMemoryRequirements(device, lin, &mr);
      ls = mr.size;
   }
   if (r_opt == VK_SUCCESS) {
      VkMemoryRequirements mr;
      vkGetImageMemoryRequirements(device, opt, &mr);
      os = mr.size;
   }
   if (r_nm == VK_SUCCESS) {
      VkMemoryRequirements mr;
      vkGetImageMemoryRequirements(device, nonmut, &mr);
      ns = mr.size;
   }
   /* Every call site uses a size at which tiled storage is padded above the
    * linear layout: 500x500 for uncompressed, 96x96 for BC. */
   const char *verdict = os > ls ? "tiled"
                       : os < ls ? "linear"
                       : "linear (opt == lin at this padded size)";
   printf("  LAYOUT %-19s %ux%u %uB/texel  memreq lin=0x%llx nonmut=0x%llx "
          "opt=0x%llx -> %s  (sparse+mutable+no-list create=%s, informational: "
          "sparse-create is not a layout gate when asserts are compiled out)\n",
          format_name(base), w, h, bpt, (unsigned long long)ls,
          (unsigned long long)ns, (unsigned long long)os, verdict,
          vkerr(r_sp));
   if (lin != VK_NULL_HANDLE) vkDestroyImage(device, lin, NULL);
   if (opt != VK_NULL_HANDLE) vkDestroyImage(device, opt, NULL);
   if (nonmut != VK_NULL_HANDLE) vkDestroyImage(device, nonmut, NULL);
   if (sparse != VK_NULL_HANDLE) vkDestroyImage(device, sparse, NULL);
}

/*
 * Raw readback through one view: uploads `src` into image (base format),
 * dispatches `pipe` sampling `view_fmt`, compares the 2-word-per-texel
 * output against expected[2*i], expected[2*i+1].
 */
static int
raw_view_read(VkImage img, VkFormat base_fmt, VkFormat view_fmt, VkPipeline pipe,
              VkBuffer src, uint32_t w, uint32_t h, VkBuffer dst,
              VkDeviceMemory dst_mem, const uint32_t *expected,
              const char *label)
{
   VkImageView view = VK_NULL_HANDLE;
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = img,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = view_fmt,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   VkResult rv = vkCreateImageView(device, &vci, NULL, &view);
   if (rv != VK_SUCCESS) {
      printf("  %s view %s: create %s -> SKIP\n", label, format_name(view_fmt),
             vkerr(rv));
      return 0;
   }

   VkDescriptorImageInfo dii = {
      .sampler = sampler,
      .imageView = view,
      .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   };
   VkDescriptorBufferInfo dbi = {.buffer = dst, .offset = 0,
                                 .range = VK_WHOLE_SIZE};
   VkDescriptorSetAllocateInfo dai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = NULL,
      .descriptorSetCount = 1,
      .pSetLayouts = &layout1,
   };
   (void)dai;
   VkDescriptorPool dp;
   VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                                 {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 2,
      .pPoolSizes = ps,
   };
   CHK(vkCreateDescriptorPool(device, &dpci, NULL, &dp));
   dai.descriptorPool = dp;
   VkDescriptorSet set;
   CHK(vkAllocateDescriptorSets(device, &dai, &set));
   VkWriteDescriptorSet wr[2] = {
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
       .dstSet = set,
       .dstBinding = 0,
       .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .pImageInfo = &dii},
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
       .dstSet = set,
       .dstBinding = 1,
       .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       .pBufferInfo = &dbi},
   };
   vkUpdateDescriptorSets(device, 2, wr, 0, NULL);

   VkCommandBuffer cb;
   begin_cb(&cb);
   barrier_to_transfer_dst(cb, img);
   VkBufferImageCopy region = {
      .bufferOffset = 0,
      .bufferRowLength = 0,
      .bufferImageHeight = 0,
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageOffset = {0, 0, 0},
      .imageExtent = {w, h, 1},
   };
   vkCmdCopyBufferToImage(cb, src, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          1, &region);
   barrier_to_shader_read(cb, img);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl1, 0, 1,
                           &set, 0, NULL);
   vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
   submit_cb(cb);

   void *map;
   CHK(vkMapMemory(device, dst_mem, 0, 2ull * w * h * 4, 0, &map));
   const uint32_t *got = map;
   uint64_t diff = 0;
   for (uint32_t i = 0; i < w * h; i++)
      if (got[2 * i] != expected[2 * i] ||
          got[2 * i + 1] != expected[2 * i + 1])
         diff++;
   printf("  READ [%s] fill -> [%s] view : %llu/%u texels differ -> %s\n",
          format_name(base_fmt), format_name(view_fmt),
          (unsigned long long)diff, w * h,
          diff ? "MISMATCH" : "EXACT");
   if (diff) {
      for (uint32_t i = 0; i < w * h; i++)
         if (got[2 * i] != expected[2 * i] ||
             got[2 * i + 1] != expected[2 * i + 1]) {
            printf("    first diff at (%u,%u): got %08x %08x want %08x %08x\n",
                   i % w, i / w, got[2 * i], got[2 * i + 1],
                   expected[2 * i], expected[2 * i + 1]);
            break;
         }
   }
   vkUnmapMemory(device, dst_mem);
   vkDestroyDescriptorPool(device, dp, NULL);
   vkDestroyImageView(device, view, NULL);
   return diff ? 1 : 0;
}

struct raw_case {
   const char *tag;
   VkFormat base;
   VkFormat peer;
   const uint32_t *spv_base;
   size_t nwords_base;
   const uint32_t *spv_peer;
   size_t nwords_peer;
   uint32_t bpt;
   int read_base;
};

static int
run_raw_case(const struct raw_case *c)
{
   printf("=== %s: %s (base) -> %s (peer view) ===\n", c->tag,
          format_name(c->base), format_name(c->peer));
   if (!view_supported(c->base) || !view_supported(c->peer)) {
      printf("  format unsupported for sampled image -> SKIP\n");
      return 0;
   }
   layout_report(c->base, W, H, c->bpt);

   VkImage img;
   VkResult ri = create_image(c->base, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                              VK_IMAGE_TILING_OPTIMAL,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 VK_IMAGE_USAGE_SAMPLED_BIT,
                              W, H, &img);
   if (ri != VK_SUCCESS) {
      printf("  create image: %s -> SKIP\n", vkerr(ri));
      return 0;
   }
   VkDeviceMemory imem = alloc_image_mem(img, NULL);

   const size_t img_bytes = (size_t)W * H * c->bpt;
   VkDeviceMemory smem, dmem;
   VkBuffer src = make_buffer(img_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &smem);
   VkBuffer dst = make_buffer(2ull * W * H * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              &dmem);

   void *map;
   CHK(vkMapMemory(device, smem, 0, img_bytes, 0, &map));
   uint8_t *pat = malloc(img_bytes);
   pattern_fill(pat, img_bytes);
   memcpy(map, pat, img_bytes);
   vkUnmapMemory(device, smem);

   uint32_t *expected = calloc(2ull * W * H, sizeof(uint32_t));
   for (uint32_t i = 0; i < W * H; i++) {
      if (c->bpt == 1) {
         expected[2 * i] = pat[i];
         expected[2 * i + 1] = 0;
      } else if (c->bpt == 4) {
         expected[2 * i] = (uint32_t)pat[4 * i] |
                           ((uint32_t)pat[4 * i + 1] << 8) |
                           ((uint32_t)pat[4 * i + 2] << 16) |
                           ((uint32_t)pat[4 * i + 3] << 24);
         expected[2 * i + 1] = 0;
      } else { /* 8 bytes */
         expected[2 * i] = (uint32_t)pat[8 * i] |
                           ((uint32_t)pat[8 * i + 1] << 8) |
                           ((uint32_t)pat[8 * i + 2] << 16) |
                           ((uint32_t)pat[8 * i + 3] << 24);
         expected[2 * i + 1] = (uint32_t)pat[8 * i + 4] |
                               ((uint32_t)pat[8 * i + 5] << 8) |
                               ((uint32_t)pat[8 * i + 6] << 16) |
                               ((uint32_t)pat[8 * i + 7] << 24);
      }
   }

   VkPipeline p_base =
      make_pipeline(c->spv_base, c->nwords_base, pl1);
   VkPipeline p_peer =
      make_pipeline(c->spv_peer, c->nwords_peer, pl1);

   int bad = 0;
   char lbl[128];
   snprintf(lbl, sizeof(lbl), "%s", c->tag);
   if (c->read_base)
      bad += raw_view_read(img, c->base, c->base, p_base, src, W, H, dst,
                           dmem, expected, lbl);
   else
      printf("  READ [%s] base format sampled with normalized shader: skipped "
             "here (peer read below)\n", format_name(c->base));
   bad += raw_view_read(img, c->base, c->peer, p_peer, src, W, H, dst,
                        dmem, expected, lbl);

   vkDestroyPipeline(device, p_base, NULL);
   vkDestroyPipeline(device, p_peer, NULL);
   free(expected);
   free(pat);
   vkDestroyBuffer(device, src, NULL);
   vkDestroyBuffer(device, dst, NULL);
   vkFreeMemory(device, smem, NULL);
   vkFreeMemory(device, dmem, NULL);
   vkDestroyImage(device, img, NULL);
   vkFreeMemory(device, imem, NULL);
   return bad;
}

/* ---- block-compressed cases (two sampled views at once) ---- */

struct bits {
   uint8_t b[16];
   unsigned pos;
};

static void
put_bits(struct bits *w, unsigned val, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      if ((val >> i) & 1)
         w->b[(w->pos + i) / 8] |= (uint8_t)(1u << ((w->pos + i) % 8));
   }
   w->pos += n;
}

static float
srgb_to_linear(float c)
{
   if (c <= 0.04045f)
      return c / 12.92f;
   return powf((c + 0.055f) / 1.055f, 2.4f);
}

static void
bc1_block(uint32_t k, uint8_t out[8], float lin_u[4], float lin_s[4])
{
   uint32_t h = k * 2654435761u + 0x9e3779b9u;
   uint32_t r5 = (h >> 0) & 31, g6 = (h >> 5) & 63, b5 = (h >> 11) & 31;
   uint32_t r8 = (r5 << 3) | (r5 >> 2);
   uint32_t g8 = (g6 << 2) | (g6 >> 4);
   uint32_t b8 = (b5 << 3) | (b5 >> 2);
   uint16_t c = (uint16_t)((r5 << 11) | (g6 << 5) | b5);
   memset(out, 0, 8);
   out[0] = c & 0xff;
   out[1] = c >> 8;
   out[2] = c & 0xff;
   out[3] = c >> 8;
   float r = r8 / 255.0f, g = g8 / 255.0f, b = b8 / 255.0f;
   lin_u[0] = r; lin_u[1] = g; lin_u[2] = b; lin_u[3] = 1.0f;
   lin_s[0] = srgb_to_linear(r);
   lin_s[1] = srgb_to_linear(g);
   lin_s[2] = srgb_to_linear(b);
   lin_s[3] = 1.0f;
}

static void
bc7_block(uint32_t k, uint8_t out[16], float lin_u[4], float lin_s[4])
{
   uint32_t h = k * 40503u + 0x85ebca6bu;
   uint32_t raw[4] = {(h >> 0) & 127, (h >> 7) & 127, (h >> 14) & 127, 127};
   memset(out, 0, 16);
   struct bits w = {.pos = 0};
   put_bits(&w, 0, 6);
   put_bits(&w, 1, 1);
   for (int ch = 0; ch < 4; ch++) {
      put_bits(&w, raw[ch], 7);
      put_bits(&w, raw[ch], 7);
   }
   put_bits(&w, 0, 1); /* p0 */
   put_bits(&w, 0, 1); /* p1 */
   put_bits(&w, 0, 3); /* anchor index */
   for (int i = 1; i < 16; i++)
      put_bits(&w, 0, 4);
   memcpy(out, w.b, 16);
   float c[4];
   for (int i = 0; i < 4; i++)
      c[i] = (float)(raw[i] << 1) / 255.0f;
   for (int i = 0; i < 4; i++)
      lin_u[i] = c[i];
   lin_s[0] = srgb_to_linear(c[0]);
   lin_s[1] = srgb_to_linear(c[1]);
   lin_s[2] = srgb_to_linear(c[2]);
   lin_s[3] = c[3];
}

static float
u2f(uint32_t u)
{
   float f;
   memcpy(&f, &u, 4);
   return f;
}

static int
run_compressed_case(const char *tag, VkFormat base, VkFormat peer, int bc7)
{
   const uint32_t Wc = 512, Hc = 512;
   const uint32_t blk = 4;
   const uint32_t bw = Wc / blk, bh = Hc / blk;
   const uint32_t bpb = bc7 ? 16 : 8;
   printf("=== %s: %s (base) -> %s (peer view) ===\n", tag, format_name(base),
          format_name(peer));
   if (!view_supported(base) || !view_supported(peer)) {
      printf("  format unsupported for sampled image -> SKIP\n");
      return 0;
   }
   /* 96x96 is a multiple of the 4x4 block size but not of the 64x64
    * tiled superblock: memreq separates tiled from linear for BC too. */
   layout_report(base, 96, 96, 1);

   VkImage img;
   VkResult ri = create_image(base, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                              VK_IMAGE_TILING_OPTIMAL,
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                 VK_IMAGE_USAGE_SAMPLED_BIT,
                              Wc, Hc, &img);
   if (ri != VK_SUCCESS) {
      printf("  create image: %s -> SKIP\n", vkerr(ri));
      return 0;
   }
   VkDeviceMemory imem = alloc_image_mem(img, NULL);

   const size_t nblocks = (size_t)bw * bh;
   const size_t src_bytes = nblocks * bpb;
   VkDeviceMemory smem, dmem;
   VkBuffer src = make_buffer(src_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &smem);
   VkBuffer dst = make_buffer((VkDeviceSize)Wc * Hc * 8 * 4,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &dmem);

   void *map;
   CHK(vkMapMemory(device, smem, 0, src_bytes, 0, &map));
   uint8_t *blocks = map;
   float *exp_u = malloc(sizeof(float) * 4 * Wc * Hc);
   float *exp_s = malloc(sizeof(float) * 4 * Wc * Hc);
   for (uint32_t by = 0; by < bh; by++)
      for (uint32_t bx = 0; bx < bw; bx++) {
         uint32_t k = by * bw + bx;
         float u[4], s[4];
         if (bc7)
            bc7_block(k, blocks + k * bpb, u, s);
         else
            bc1_block(k, blocks + k * bpb, u, s);
         for (uint32_t dy = 0; dy < 4; dy++)
            for (uint32_t dx = 0; dx < 4; dx++) {
               uint32_t px = bx * 4 + dx, py = by * 4 + dy;
               size_t o = (size_t)(py * Wc + px) * 4;
               memcpy(exp_u + o, u, sizeof(u));
               memcpy(exp_s + o, s, sizeof(s));
            }
      }
   vkUnmapMemory(device, smem);

   VkImageView views[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
   VkFormat vfmts[2] = {base, peer};
   int skip = 0;
   for (int i = 0; i < 2; i++) {
      VkImageViewCreateInfo vci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = img,
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = vfmts[i],
         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
      };
      VkResult rv = vkCreateImageView(device, &vci, NULL, &views[i]);
      if (rv != VK_SUCCESS) {
         printf("  view %s create %s -> SKIP\n", format_name(vfmts[i]), vkerr(rv));
         skip = 1;
      }
   }
   if (skip) {
      for (int i = 0; i < 2; i++)
         if (views[i]) vkDestroyImageView(device, views[i], NULL);
      vkDestroyBuffer(device, src, NULL);
      vkDestroyBuffer(device, dst, NULL);
      vkFreeMemory(device, smem, NULL);
      vkFreeMemory(device, dmem, NULL);
      vkDestroyImage(device, img, NULL);
      vkFreeMemory(device, imem, NULL);
      free(exp_u); free(exp_s);
      return 0;
   }

   VkDescriptorPool dp;
   VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2},
                                 {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 1,
      .poolSizeCount = 2,
      .pPoolSizes = ps,
   };
   CHK(vkCreateDescriptorPool(device, &dpci, NULL, &dp));
   VkDescriptorSetAllocateInfo dai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = dp,
      .descriptorSetCount = 1,
      .pSetLayouts = &layout2,
   };
   VkDescriptorSet set;
   CHK(vkAllocateDescriptorSets(device, &dai, &set));
   VkDescriptorImageInfo dii[2] = {
      {.sampler = sampler, .imageView = views[0],
       .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
      {.sampler = sampler, .imageView = views[1],
       .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
   };
   VkDescriptorBufferInfo dbi = {.buffer = dst, .offset = 0,
                                 .range = VK_WHOLE_SIZE};
   VkWriteDescriptorSet wr[3] = {
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
       .dstBinding = 0, .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .pImageInfo = &dii[0]},
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
       .dstBinding = 1, .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .pImageInfo = &dii[1]},
      {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
       .dstBinding = 2, .descriptorCount = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       .pBufferInfo = &dbi},
   };
   vkUpdateDescriptorSets(device, 3, wr, 0, NULL);

   VkPipeline pipe =
      make_pipeline(a740_nolist_cross_view_f8_spv,
                    sizeof(a740_nolist_cross_view_f8_spv) / 4, pl2);
   VkCommandBuffer cb;
   begin_cb(&cb);
   barrier_to_transfer_dst(cb, img);
   VkBufferImageCopy region = {
      .bufferOffset = 0, .bufferRowLength = 0, .bufferImageHeight = 0,
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .imageOffset = {0, 0, 0}, .imageExtent = {Wc, Hc, 1},
   };
   vkCmdCopyBufferToImage(cb, src, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          1, &region);
   barrier_to_shader_read(cb, img);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl2, 0, 1, &set,
                           0, NULL);
   vkCmdDispatch(cb, Wc / 8, Hc / 8, 1);
   submit_cb(cb);

   CHK(vkMapMemory(device, dmem, 0, (VkDeviceSize)Wc * Hc * 8 * 4, 0, &map));
   uint32_t *got = map;
   uint64_t diff_u = 0, diff_s = 0;
   float max_u = 0, max_s = 0;
   for (uint32_t i = 0; i < Wc * Hc; i++) {
      for (int ch = 0; ch < 4; ch++) {
         float gu = u2f(got[8 * i + ch]);
         float gs = u2f(got[8 * i + 4 + ch]);
         float eu = exp_u[4 * i + ch];
         float es = exp_s[4 * i + ch];
         float du = fabsf(gu - eu);
         float ds = fabsf(gs - es);
         if (du > max_u) max_u = du;
         if (ds > max_s) max_s = ds;
         if (du > 0.005f) diff_u++;
         if (ds > 0.005f) diff_s++;
      }
   }
   printf("  VIEW %s (base): %llu/%u components differ, max err %.5f -> %s\n",
          format_name(base), (unsigned long long)diff_u, Wc * Hc * 4,
          max_u, diff_u ? "MISMATCH" : "EXACT");
   printf("  VIEW %s (peer): %llu/%u components differ, max err %.5f -> %s\n",
          format_name(peer), (unsigned long long)diff_s, Wc * Hc * 4,
          max_s, diff_s ? "MISMATCH" : "EXACT");
   if (diff_u || diff_s) {
      for (uint32_t i = 0; i < Wc * Hc; i++) {
         float gu = u2f(got[8 * i]), gs = u2f(got[8 * i + 4]);
         if (fabsf(gu - exp_u[4 * i]) > 0.005f ||
             fabsf(gs - exp_s[4 * i]) > 0.005f) {
            printf("    first diff at (%u,%u): U %.4f want %.4f; S %.4f want "
                   "%.4f\n", i % Wc, i / Wc, gu, exp_u[4 * i], gs,
                   exp_s[4 * i]);
            break;
         }
      }
   }
   vkUnmapMemory(device, dmem);
   vkDestroyPipeline(device, pipe, NULL);
   vkDestroyDescriptorPool(device, dp, NULL);
   for (int i = 0; i < 2; i++) vkDestroyImageView(device, views[i], NULL);
   vkDestroyBuffer(device, src, NULL);
   vkDestroyBuffer(device, dst, NULL);
   vkFreeMemory(device, smem, NULL);
   vkFreeMemory(device, dmem, NULL);
   vkDestroyImage(device, img, NULL);
   vkFreeMemory(device, imem, NULL);
   free(exp_u); free(exp_s);
   return (diff_u || diff_s) ? 1 : 0;
}

int
main(void)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-nolist-cross-view-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ic = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHK(vkCreateInstance(&ic, NULL, &instance));
   uint32_t n = 0;
   CHK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   VkPhysicalDevice *devs = calloc(n, sizeof(*devs));
   CHK(vkEnumeratePhysicalDevices(instance, &n, devs));
   phys = devs[0];
   free(devs);
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(phys, &props);
   printf("device: %s\n", props.deviceName);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties *q = calloc(qn, sizeof(*q));
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, q);
   uint32_t qi = UINT32_MAX;
   for (uint32_t i = 0; i < qn; i++)
      if (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qi = i; break; }
   free(q);
   if (qi == UINT32_MAX) { fprintf(stderr, "no compute queue\n"); return 2; }
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qi,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHK(vkCreateDevice(phys, &dci, NULL, &device));
   vkGetDeviceQueue(device, qi, 0, &queue);
   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qi,
   };
   CHK(vkCreateCommandPool(device, &pci, NULL, &pool));

   VkSamplerCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   };
   CHK(vkCreateSampler(device, &sci, NULL, &sampler));

   VkDescriptorSetLayoutBinding b1[2] = {
      {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
      {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
   };
   VkDescriptorSetLayoutCreateInfo sl1 = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2, .pBindings = b1,
   };
   CHK(vkCreateDescriptorSetLayout(device, &sl1, NULL, &layout1));
   VkPipelineLayoutCreateInfo pli1 = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &layout1,
   };
   CHK(vkCreatePipelineLayout(device, &pli1, NULL, &pl1));

   VkDescriptorSetLayoutBinding b2[3] = {
      {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
      {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
      {.binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
   };
   VkDescriptorSetLayoutCreateInfo sl2 = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 3, .pBindings = b2,
   };
   CHK(vkCreateDescriptorSetLayout(device, &sl2, NULL, &layout2));
   VkPipelineLayoutCreateInfo pli2 = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1, .pSetLayouts = &layout2,
   };
   CHK(vkCreatePipelineLayout(device, &pli2, NULL, &pl2));

   int bad = 0;
   const struct raw_case raw[] = {
      {"8-bit U8->S8", VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT,
       a740_nolist_cross_view_u1_spv,
       sizeof(a740_nolist_cross_view_u1_spv) / 4,
       a740_nolist_cross_view_i1_spv,
       sizeof(a740_nolist_cross_view_i1_spv) / 4, 1, 1},
      {"8-bit S8->U8", VK_FORMAT_R8_SINT, VK_FORMAT_R8_UINT,
       a740_nolist_cross_view_i1_spv,
       sizeof(a740_nolist_cross_view_i1_spv) / 4,
       a740_nolist_cross_view_u1_spv,
       sizeof(a740_nolist_cross_view_u1_spv) / 4, 1, 1},
      {"64-bit R32G32->R16G16B16A16", VK_FORMAT_R32G32_UINT,
       VK_FORMAT_R16G16B16A16_UINT, a740_nolist_cross_view_u2_spv,
       sizeof(a740_nolist_cross_view_u2_spv) / 4,
       a740_nolist_cross_view_u4_spv,
       sizeof(a740_nolist_cross_view_u4_spv) / 4, 8, 1},
      {"64-bit R16G16B16A16->R32G32", VK_FORMAT_R16G16B16A16_UINT,
       VK_FORMAT_R32G32_UINT, a740_nolist_cross_view_u4_spv,
       sizeof(a740_nolist_cross_view_u4_spv) / 4,
       a740_nolist_cross_view_u2_spv,
       sizeof(a740_nolist_cross_view_u2_spv) / 4, 8, 1},
      {"32-bit control RGBA8->R32", VK_FORMAT_R8G8B8A8_UNORM,
       VK_FORMAT_R32_UINT, a740_nolist_cross_view_u1_spv,
       sizeof(a740_nolist_cross_view_u1_spv) / 4,
       a740_nolist_cross_view_u1_spv,
       sizeof(a740_nolist_cross_view_u1_spv) / 4, 4, 0},
   };
   for (size_t i = 0; i < sizeof(raw) / sizeof(raw[0]); i++)
      bad += run_raw_case(&raw[i]);

   bad += run_compressed_case("BC1 UNORM->SRGB", VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
                              VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 0);
   bad += run_compressed_case("BC7 UNORM->SRGB", VK_FORMAT_BC7_UNORM_BLOCK,
                              VK_FORMAT_BC7_SRGB_BLOCK, 1);

   printf("RESULT: %s (%d mismatching rows)\n", bad ? "FAIL" : "ALL EXACT",
          bad);
   return bad ? 1 : 0;
}
