/*
 * Non-clear content roundtrip for the format-list classes 0011/0012 make
 * UBWC-compatible (R16_*, R10G10B10A2_*, and the _SFLOAT members of the
 * integer families).
 *
 * a740-ubwc-list-clearval-probe.c covers the clear paths.  What it cannot say
 * is whether an arbitrary texel pattern survives in a UBWC image whose format
 * list mixes integer and float members, and whether a view of another member
 * of that list re-reads exactly the bits that were written - which is what a
 * D3D client does with an R16_TYPELESS resource and typed views of it.  A
 * clear exercises the driver's own bookkeeping; this is the data path.
 *
 * Per case, per mip (levels 0 and 1 of a 64x32 image):
 *
 *   raw    - vkCmdCopyBufferToImage writes a per-texel pattern,
 *            vkCmdCopyImageToBuffer reads it back; the image must return the
 *            bytes it was given, and so must a control image of the same base
 *            format with no MUTABLE_FORMAT bit and no format list.
 *   load   - a compute imageLoad through a peer view (another member of the
 *            list) must return the components those bits encode: raw for an
 *            integer view, the widened value for a float view.
 *   store  - a compute imageStore through the peer view, then the base-format
 *            readback must show the bits that value encodes.
 *
 * Only shapes whose result the Specification defines gate the verdict: the
 * copies define the texel layout, and imageLoad/imageStore ordered by the
 * barriers issued here define the component values.  Float patterns are kept
 * normal (no infinity, NaN or subnormal) so the half and float encodings are
 * exact and do not depend on a denormal policy.
 *
 * Exit code 0 when every phase matches, 1 on any mismatch, 2 on setup error.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-ubwc-list-roundtrip-spv.h"

#define MAX_WORDS 4
#define MIPS 2
#define NSLOTS 13

static uint32_t W0 = 64, H0 = 32;

#define CHECK(x)                                                          \
   do {                                                                   \
      VkResult r_ = (x);                                                  \
      if (r_ != VK_SUCCESS) {                                             \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,    \
                 #x, (int)r_);                                            \
         exit(2);                                                         \
      }                                                                   \
   } while (0)

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static uint32_t queue_family;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout pipe_layout;
static VkPipeline pipe;
static VkDescriptorPool desc_pool;
static VkImageView slot_view[NSLOTS];   /* dummies, one per shader slot */
static VkImage slot_img[NSLOTS];
static VkDeviceMemory slot_mem[NSLOTS];

/* The view formats the shader declares, in the order of its slot numbers. */
static const VkFormat slot_fmt[NSLOTS] = {
   VK_FORMAT_R16_UINT,
   VK_FORMAT_R16G16_UINT,
   VK_FORMAT_R16G16B16A16_UINT,
   VK_FORMAT_R32_UINT,
   VK_FORMAT_R32G32_UINT,
   VK_FORMAT_R32G32B32A32_UINT,
   VK_FORMAT_A2B10G10R10_UINT_PACK32,
   VK_FORMAT_R16_SFLOAT,
   VK_FORMAT_R16G16_SFLOAT,
   VK_FORMAT_R16G16B16A16_SFLOAT,
   VK_FORMAT_R32_SFLOAT,
   VK_FORMAT_R32G32_SFLOAT,
   VK_FORMAT_R32G32B32A32_SFLOAT,
};

static const char *slot_name[NSLOTS] = {
   "R16_UINT",      "R16G16_UINT",      "R16G16B16A16_UINT",
   "R32_UINT",      "R32G32_UINT",      "R32G32B32A32_UINT",
   "A2B10G10R10_UINT", "R16_SFLOAT",    "R16G16_SFLOAT",
   "R16G16B16A16_SFLOAT", "R32_SFLOAT", "R32G32_SFLOAT",
   "R32G32B32A32_SFLOAT",
};

static int
slot_of(VkFormat fmt)
{
   for (uint32_t i = 0; i < NSLOTS; i++)
      if (slot_fmt[i] == fmt)
         return (int)i;
   fprintf(stderr, "no shader slot for format %d\n", (int)fmt);
   exit(2);
}

enum peer_kind {
   K_UINT,       /* raw components; imageLoad of an integer view */
   K_F16,        /* 16-bit channels widened to float32 */
   K_F32,        /* 32-bit channels, the bits themselves */
   K_UINT_PACK10 /* one packed word read back as 10:10:10:2 components */
};

struct peer {
   VkFormat fmt;
   enum peer_kind kind;
};

struct rt_case {
   const char *name;
   VkFormat base;
   VkFormat list[5];
   uint32_t nlist;
   uint32_t chan;      /* channels of the base format */
   uint32_t lane_bits; /* bits per channel of the base format */
   struct peer peers[3];
   uint32_t npeers;
};

/* The view lists are the ones the clients build, so the shapes are the ones
 * that reach a driver: vkd3d-proton's dxgi_format_compatibility_list and
 * DXVK's g_dxgiFamilies. */
static const struct rt_case cases[] = {
   /* vkd3d-proton DXGI_FORMAT_R16_TYPELESS: base VK_FORMAT_R16_UINT. */
   {"R16_TYPELESS (vkd3d list)", VK_FORMAT_R16_UINT,
    {VK_FORMAT_R16_UINT, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_SINT,
     VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM},
    5, 1, 16,
    {{VK_FORMAT_R16_UINT, K_UINT}, {VK_FORMAT_R16_SFLOAT, K_F16}}, 2},
   /* DXVK DXGI_FORMAT_R16_TYPELESS: base VK_FORMAT_R16_UNORM. */
   {"R16_TYPELESS (DXVK family)", VK_FORMAT_R16_UNORM,
    {VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT,
     VK_FORMAT_R16_SINT, VK_FORMAT_R16_SFLOAT},
    5, 1, 16,
    {{VK_FORMAT_R16_UINT, K_UINT}, {VK_FORMAT_R16_SFLOAT, K_F16}}, 2},
   {"R10G10B10A2_TYPELESS", VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    {VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_FORMAT_A2B10G10R10_UNORM_PACK32},
    2, 1, 32, {{VK_FORMAT_A2B10G10R10_UINT_PACK32, K_UINT_PACK10}}, 1},
   {"R32_TYPELESS", VK_FORMAT_R32_UINT,
    {VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32_SFLOAT},
    3, 1, 32, {{VK_FORMAT_R32_SFLOAT, K_F32}}, 1},
   {"R32G32_TYPELESS", VK_FORMAT_R32G32_UINT,
    {VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT, VK_FORMAT_R32G32_SFLOAT},
    3, 2, 32, {{VK_FORMAT_R32G32_SFLOAT, K_F32}}, 1},
   {"R32G32B32A32_TYPELESS", VK_FORMAT_R32G32B32A32_UINT,
    {VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT,
     VK_FORMAT_R32G32B32A32_SFLOAT},
    3, 4, 32, {{VK_FORMAT_R32G32B32A32_SFLOAT, K_F32}}, 1},
   {"R16G16_TYPELESS", VK_FORMAT_R16G16_UINT,
    {VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16_SFLOAT},
    3, 2, 16,
    {{VK_FORMAT_R16G16_UINT, K_UINT}, {VK_FORMAT_R16G16_SFLOAT, K_F16}}, 2},
   {"R16G16B16A16_TYPELESS", VK_FORMAT_R16G16B16A16_UINT,
    {VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT,
     VK_FORMAT_R16G16B16A16_SFLOAT},
    3, 4, 16,
    {{VK_FORMAT_R16G16B16A16_UINT, K_UINT},
     {VK_FORMAT_R16G16B16A16_SFLOAT, K_F16}}, 2},
   /* The same image with the smallest list that needs 0012: if only the float
    * load fails here, the list length has nothing to do with it. */
   {"RGBA16_UINT + {UINT,SFLOAT}", VK_FORMAT_R16G16B16A16_UINT,
    {VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SFLOAT},
    2, 4, 16,
    {{VK_FORMAT_R16G16B16A16_UINT, K_UINT},
     {VK_FORMAT_R16G16B16A16_SFLOAT, K_F16}}, 2},
   /* DXVK's DXGI_FORMAT_R16G16B16A16_TYPELESS family has UNORM base. */
   {"RGBA16_TYPELESS (DXVK family)", VK_FORMAT_R16G16B16A16_UNORM,
    {VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM,
     VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT,
     VK_FORMAT_R16G16B16A16_SFLOAT},
    5, 4, 16,
    {{VK_FORMAT_R16G16B16A16_UINT, K_UINT},
     {VK_FORMAT_R16G16B16A16_SFLOAT, K_F16}}, 2},
   /* The same class seen from the float side: the base format is the float
    * member, so a failing float load here is not about mixing members. */
   {"R16G16B16A16_SFLOAT base", VK_FORMAT_R16G16B16A16_SFLOAT,
    {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UINT},
    2, 4, 16,
    {{VK_FORMAT_R16G16B16A16_SFLOAT, K_F16},
     {VK_FORMAT_R16G16B16A16_UINT, K_UINT}}, 2},
};

static const char *fmt_name(VkFormat f);

static uint32_t
lcg(uint32_t *s)
{
   *s = *s * 1664525u + 1013904223u;
   return *s;
}

/* Keep the exponent field inside the normal range so the encodings below are
 * exact and independent of any denormal or NaN policy. */
static uint16_t
normal16(uint32_t r)
{
   uint32_t exp = ((r >> 15) & 0x1f) % 29u + 1u; /* 1..29 */
   return (uint16_t)((r & 0x8000u) | (exp << 10) | (r & 0x3ffu));
}

static uint32_t
normal32(uint32_t r)
{
   uint32_t exp = ((r >> 23) & 0xff) % 252u + 1u; /* 1..252 */
   return (r & 0x807fffffu) | (exp << 23);
}

static uint32_t
f16_bits_to_f32_bits(uint16_t h)
{
   uint32_t sign = (uint32_t)(h & 0x8000) << 16;
   uint32_t exp = (h >> 10) & 0x1f;
   uint32_t man = h & 0x3ff;
   if (exp == 0)
      return sign; /* normal16() never produces it */
   return sign | ((exp - 15 + 127) << 23) | (man << 13);
}

static uint16_t
f32_bits_to_f16_bits(uint32_t b)
{
   uint32_t sign = (b >> 16) & 0x8000;
   int32_t exp = (int32_t)((b >> 23) & 0xff) - 127 + 15;
   uint32_t man = b & 0x7fffff;
   if (exp <= 0)
      return (uint16_t)sign;
   if (exp >= 31)
      return (uint16_t)(sign | 0x7c00);
   return (uint16_t)(sign | ((uint32_t)exp << 10) | (man >> 13));
}

static uint32_t
bpt(const struct rt_case *c)
{
   return c->chan * c->lane_bits / 8;
}

/* SSBO words per texel for one peer view: the packed 10:10:10:2 format hands
 * out four components for the one word it stores. */
static uint32_t
peer_words(const struct rt_case *c, const struct peer *p)
{
   return p->kind == K_UINT_PACK10 ? 4 : c->chan;
}

static uint32_t
raw_lane(const uint8_t *raw, size_t texel, uint32_t i, const struct rt_case *c)
{
   const uint8_t *q = raw + texel * bpt(c) + (size_t)i * (c->lane_bits / 8);
   uint32_t v = 0;
   memcpy(&v, q, c->lane_bits / 8);
   return v;
}

static void
put_lane(uint8_t *raw, size_t texel, uint32_t i, const struct rt_case *c,
         uint32_t v)
{
   memcpy(raw + texel * bpt(c) + (size_t)i * (c->lane_bits / 8), &v,
          c->lane_bits / 8);
}

/* What a peer view must report for one raw texel. */
static void
expected_load(const struct rt_case *c, const struct peer *p, const uint8_t *raw,
              size_t texel, uint32_t *out)
{
   if (p->kind == K_UINT_PACK10) {
      uint32_t w = raw_lane(raw, texel, 0, c);
      out[0] = w & 0x3ffu;
      out[1] = (w >> 10) & 0x3ffu;
      out[2] = (w >> 20) & 0x3ffu;
      out[3] = (w >> 30) & 3u;
      return;
   }
   for (uint32_t i = 0; i < c->chan; i++) {
      uint32_t lane = raw_lane(raw, texel, i, c);
      out[i] = p->kind == K_F16 ? f16_bits_to_f32_bits((uint16_t)lane) : lane;
   }
}

/* What the raw texel must hold after storing those component words. */
static void
expected_store(const struct rt_case *c, const struct peer *p,
               const uint32_t *words, uint8_t *raw)
{
   if (p->kind == K_UINT_PACK10) {
      uint32_t w = (words[0] & 0x3ffu) | ((words[1] & 0x3ffu) << 10) |
                   ((words[2] & 0x3ffu) << 20) | ((words[3] & 3u) << 30);
      memcpy(raw, &w, c->lane_bits / 8);
      return;
   }
   for (uint32_t i = 0; i < c->chan; i++) {
      uint32_t lane =
         p->kind == K_F16 ? f32_bits_to_f16_bits(words[i]) : words[i];
      put_lane(raw, 0, i, c, lane);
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
   fprintf(stderr, "no memory type\n");
   exit(2);
}

static VkDeviceMemory
bind(VkDeviceSize size, uint32_t type, VkBuffer b, VkImage im)
{
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = type,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(device, &ai, NULL, &mem));
   if (b)
      CHECK(vkBindBufferMemory(device, b, mem, 0));
   else
      CHECK(vkBindImageMemory(device, im, mem, 0));
   return mem;
}

/* Host-visible buffer plus its mapping. */
static void
host_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf,
            VkDeviceMemory *mem, void **map)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(device, &bci, NULL, buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(device, *buf, &req);
   *mem = bind(req.size,
               find_memory(req.memoryTypeBits,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
               *buf, VK_NULL_HANDLE);
   CHECK(vkMapMemory(device, *mem, 0, size, 0, map));
}

static void
free_host_buffer(VkBuffer buf, VkDeviceMemory mem)
{
   vkUnmapMemory(device, mem);
   vkFreeMemory(device, mem, NULL);
   vkDestroyBuffer(device, buf, NULL);
}

static VkImage
make_image(VkFormat base, const VkFormat *list, uint32_t nlist, uint32_t mips,
           VkDeviceSize *size)
{
   VkImageFormatListCreateInfo li = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .viewFormatCount = nlist,
      .pViewFormats = list,
   };
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = nlist ? (const void *)&li : NULL,
      .flags = nlist ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = base,
      .extent = {W0, H0, 1},
      .mipLevels = mips,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_STORAGE_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage im;
   CHECK(vkCreateImage(device, &ici, NULL, &im));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, im, &req);
   *size = req.size;
   return im;
}

static VkImageView
make_view(VkImage im, VkFormat fmt, uint32_t mip)
{
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = im,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = fmt,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1},
   };
   VkImageView v;
   CHECK(vkCreateImageView(device, &vci, NULL, &v));
   return v;
}

static VkCommandBuffer
begin(void)
{
   VkCommandBufferAllocateInfo cai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(device, &cai, &cb));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb, &bi));
   return cb;
}

static void
end_submit(VkCommandBuffer cb)
{
   CHECK(vkEndCommandBuffer(cb));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
   vkFreeCommandBuffers(device, pool, 1, &cb);
}

/* The images stay in GENERAL: every access below is legal there, so no phase
 * can fail on a layout the driver chose differently. */
static void
barrier(VkCommandBuffer cb, VkImage im, uint32_t mip, VkAccessFlags src,
        VkAccessFlags dst)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = src,
      .dstAccessMask = dst,
      .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
      .newLayout = VK_IMAGE_LAYOUT_GENERAL,
      .image = im,
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1},
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                        1, &b);
}

static void
copy_b2i(VkCommandBuffer cb, VkBuffer src, VkImage im, uint32_t mip, uint32_t w,
         uint32_t h)
{
   VkBufferImageCopy bic = {
      .bufferRowLength = w,
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1},
      .imageExtent = {w, h, 1},
   };
   vkCmdCopyBufferToImage(cb, src, im, VK_IMAGE_LAYOUT_GENERAL, 1, &bic);
}

static void
copy_i2b(VkCommandBuffer cb, VkImage im, uint32_t mip, VkBuffer dst, uint32_t w,
         uint32_t h)
{
   VkBufferImageCopy bic = {
      .bufferRowLength = w,
      .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1},
      .imageExtent = {w, h, 1},
   };
   vkCmdCopyImageToBuffer(cb, im, VK_IMAGE_LAYOUT_GENERAL, dst, 1, &bic);
}

static void
dispatch(VkCommandBuffer cb, int slot, VkImageView view, VkBuffer ssbo,
         uint32_t w, uint32_t h, uint32_t words, int dir)
{
   VkDescriptorImageInfo ii[NSLOTS];
   for (uint32_t i = 0; i < NSLOTS; i++) {
      ii[i].imageView = (i == (uint32_t)slot) ? view : slot_view[i];
      ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      ii[i].sampler = VK_NULL_HANDLE;
   }
   VkDescriptorBufferInfo dbi = {
      .buffer = ssbo, .offset = 0, .range = VK_WHOLE_SIZE,
   };
   VkDescriptorSetAllocateInfo dai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = desc_pool,
      .descriptorSetCount = 1,
      .pSetLayouts = &set_layout,
   };
   VkDescriptorSet set;
   CHECK(vkAllocateDescriptorSets(device, &dai, &set));

   VkWriteDescriptorSet wds[NSLOTS + 1];
   for (uint32_t i = 0; i < NSLOTS; i++) {
      wds[i] = (VkWriteDescriptorSet){
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = set,
         .dstBinding = i,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
         .pImageInfo = &ii[i],
      };
   }
   wds[NSLOTS] = (VkWriteDescriptorSet){
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set,
      .dstBinding = 20,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   vkUpdateDescriptorSets(device, NSLOTS + 1, wds, 0, NULL);

   struct {
      int32_t size[2];
      int32_t slot;
      int32_t words;
      int32_t dir;
   } pc = {{(int32_t)w, (int32_t)h}, slot, (int32_t)words, dir};
   vkCmdPushConstants(cb, pipe_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                      sizeof(pc), &pc);
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0,
                           1, &set, 0, NULL);
   vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
}

/* Ask the create path rather than a format query: it is the same decision the
 * later views are made against. */
static int
storage_ok(VkFormat fmt)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = {8, 8, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_STORAGE_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkImage im;
   if (vkCreateImage(device, &ici, NULL, &im) != VK_SUCCESS)
      return 0;
   vkDestroyImage(device, im, NULL);
   return 1;
}

/* raw: fill the image, read it back, compare with what was written and with
 * the control image. */
static int
phase_raw(const struct rt_case *c, VkImage list_im, VkImage ctl_im,
          uint32_t mip, uint32_t w, uint32_t h, const uint8_t *pattern)
{
   size_t bytes = (size_t)w * h * bpt(c);
   VkBuffer src, outA, outB;
   VkDeviceMemory srcm, outAm, outBm;
   uint8_t *srcp, *pa, *pb;
   host_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src, &srcm,
               (void **)&srcp);
   host_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &outA, &outAm,
               (void **)&pa);
   host_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &outB, &outBm,
               (void **)&pb);
   memcpy(srcp, pattern, bytes);

   VkCommandBuffer cb = begin();
   barrier(cb, list_im, mip, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
   barrier(cb, ctl_im, mip, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
   copy_b2i(cb, src, list_im, mip, w, h);
   copy_b2i(cb, src, ctl_im, mip, w, h);
   end_submit(cb);

   /* The readback in a second command buffer: the end-of-command-buffer CCU
    * flush is then between the writer and the reader, so a mismatch cannot be
    * blamed on an in-submit visibility hole. */
   cb = begin();
   barrier(cb, list_im, mip, VK_ACCESS_TRANSFER_WRITE_BIT,
           VK_ACCESS_TRANSFER_READ_BIT);
   barrier(cb, ctl_im, mip, VK_ACCESS_TRANSFER_WRITE_BIT,
           VK_ACCESS_TRANSFER_READ_BIT);
   copy_i2b(cb, list_im, mip, outA, w, h);
   copy_i2b(cb, ctl_im, mip, outB, w, h);
   end_submit(cb);

   size_t bad_list = 0, bad_ctl = 0, first = (size_t)-1;
   for (size_t b = 0; b < bytes; b++) {
      if (pa[b] != pattern[b]) {
         if (first == (size_t)-1)
            first = b;
         bad_list++;
      }
      if (pb[b] != pattern[b])
         bad_ctl++;
   }
   printf("  mip%u raw-copy          list %s, control %s\n", mip,
          bad_list ? "FAIL" : "ok", bad_ctl ? "FAIL" : "ok");
   if (bad_list)
      printf("                      %zu/%zu bytes differ, first at %zu got "
             "%02x want %02x\n",
             bad_list, bytes, first, pa[first], pattern[first]);
   if (bad_ctl)
      printf("                      control differs in %zu/%zu bytes "
             "(probe setup?)\n",
             bad_ctl, bytes);

   free_host_buffer(src, srcm);
   free_host_buffer(outA, outAm);
   free_host_buffer(outB, outBm);
   return (bad_list || bad_ctl) ? 1 : 0;
}

/* load: imageLoad through a peer view must report the components the written
 * bits encode. */
static int
phase_load(const struct rt_case *c, const struct peer *p, VkImage im,
           uint32_t mip, uint32_t w, uint32_t h, const uint8_t *pattern)
{
   int slot = slot_of(p->fmt);
   if (!storage_ok(p->fmt)) {
      printf("  mip%u load  %-22s SKIP (no storage image)\n", mip,
             fmt_name(p->fmt));
      return 0;
   }

   uint32_t words = peer_words(c, p);
   size_t n = (size_t)w * h * words;
   VkBuffer ssbo;
   VkDeviceMemory mem;
   uint32_t *sp;
   host_buffer(n * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo, &mem,
               (void **)&sp);
   memset(sp, 0, n * 4);

   VkImageView view = make_view(im, p->fmt, mip);
   VkCommandBuffer cb = begin();
   barrier(cb, im, mip, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
   dispatch(cb, slot, view, ssbo, w, h, words, 0);
   end_submit(cb);

   size_t bad = 0, first_t = 0;
   uint32_t got[MAX_WORDS] = {0}, want[MAX_WORDS] = {0};
   for (size_t t = 0; t < (size_t)w * h; t++) {
      expected_load(c, p, pattern, t, want);
      for (uint32_t i = 0; i < words; i++) {
         if (sp[t * words + i] != want[i]) {
            if (!bad) {
               first_t = t;
               memcpy(got, sp + t * words, words * 4);
            }
            bad++;
            break;
         }
      }
   }
   if (bad) {
      printf("  mip%u load  %-22s FAIL texel %zu (%zu/%zu texels)\n", mip,
             fmt_name(p->fmt), first_t, bad, (size_t)w * h);
      /* A few consecutive texels: the same words everywhere means every texel
       * reads one place, and words that no texel encodes mean a wrong decode
       * rather than a wrong address. */
      for (size_t t = first_t; t < first_t + 4 && t < (size_t)w * h; t++) {
         expected_load(c, p, pattern, t, want);
         printf("      texel %4zu raw  ", t);
         for (uint32_t i = 0; i < c->chan; i++)
            printf(" %08x", raw_lane(pattern, t, i, c));
         printf("  got ");
         for (uint32_t i = 0; i < words; i++)
            printf(" %08x", sp[t * words + i]);
         printf("  want ");
         for (uint32_t i = 0; i < words; i++)
            printf(" %08x", want[i]);
         printf("\n");
      }
      uint32_t shown = 0;
      for (size_t t = 0; t < (size_t)w * h && shown < 4; t++) {
         expected_load(c, p, pattern, t, want);
         if (memcmp(want, sp + first_t * words, words * 4) != 0)
            continue;
         printf("      the words of texel %zu were read back at texel %zu"
                " (delta %zd)\n",
                t, first_t, (ptrdiff_t)first_t - (ptrdiff_t)t);
         shown++;
      }
      if (!shown)
         printf("      no texel of the pattern encodes these words\n");
   } else {
      printf("  mip%u load  %-22s ok (%08x %08x ...)\n", mip, fmt_name(p->fmt),
             sp[0], words > 1 ? sp[1] : 0);
   }

   vkDestroyImageView(device, view, NULL);
   free_host_buffer(ssbo, mem);
   return bad ? 1 : 0;
}

/* store: imageStore through a peer view, and the base-format readback must
 * show the bits that value encodes. */
/* The component words to store through one view: values whose encoding in that
 * view's format is exact, so the raw bits afterwards are known. */
static void
fill_words(const struct rt_case *c, const struct peer *p, uint32_t *wv,
           uint32_t *seed)
{
   uint32_t words = peer_words(c, p);
   for (uint32_t i = 0; i < words; i++) {
      uint32_t r = lcg(seed);
      switch (p->kind) {
      case K_UINT_PACK10:
         /* one component of a 10:10:10:2 word */
         wv[i] = i < 3 ? (r & 0x3ffu) : (r & 3u);
         break;
      case K_F16:
         /* the host hands the shader a float32 that is exactly one half */
         wv[i] = f16_bits_to_f32_bits(normal16(r));
         break;
      case K_F32:
         wv[i] = normal32(r);
         break;
      default:
         wv[i] = c->lane_bits == 16 ? normal16(r) : r;
         break;
      }
   }
}

static int
phase_store(const struct rt_case *c, const struct peer *p, VkImage im,
            uint32_t mip, uint32_t w, uint32_t h, uint32_t *seed)
{
   int slot = slot_of(p->fmt);
   if (!storage_ok(p->fmt)) {
      printf("  mip%u store %-22s SKIP (no storage image)\n", mip,
             fmt_name(p->fmt));
      return 0;
   }

   uint32_t words = peer_words(c, p);
   size_t nt = (size_t)w * h;
   uint8_t *want_raw = malloc(nt * bpt(c));
   VkBuffer ssbo, out;
   VkDeviceMemory mem, outm;
   uint32_t *sp;
   uint8_t *op;
   host_buffer(nt * words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo, &mem,
               (void **)&sp);
   host_buffer(nt * bpt(c), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &out, &outm,
               (void **)&op);

   for (size_t t = 0; t < nt; t++) {
      uint32_t wv[MAX_WORDS];
      fill_words(c, p, wv, seed);
      for (uint32_t i = 0; i < words; i++)
         sp[t * words + i] = wv[i];
      expected_store(c, p, wv, want_raw + t * bpt(c));
   }

   VkImageView view = make_view(im, p->fmt, mip);
   VkCommandBuffer cb = begin();
   barrier(cb, im, mip, VK_ACCESS_TRANSFER_READ_BIT,
           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
   dispatch(cb, slot, view, ssbo, w, h, words, 1);
   end_submit(cb);

   cb = begin();
   barrier(cb, im, mip, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   copy_i2b(cb, im, mip, out, w, h);
   end_submit(cb);

   size_t bad = 0, first = (size_t)-1;
   for (size_t b = 0; b < nt * bpt(c); b++)
      if (op[b] != want_raw[b]) {
         if (first == (size_t)-1)
            first = b;
         bad++;
      }
   if (bad) {
      printf("  mip%u store %-22s FAIL %zu/%zu bytes (first at %zu)\n", mip,
             fmt_name(p->fmt), bad, nt * bpt(c), first);
      printf("      got  ");
      for (size_t b = 0; b < bpt(c) * 2 && b < nt * bpt(c); b++)
         printf(" %02x", op[b]);
      printf("\n      want ");
      for (size_t b = 0; b < bpt(c) * 2 && b < nt * bpt(c); b++)
         printf(" %02x", want_raw[b]);
      printf("\n");
   } else {
      printf("  mip%u store %-22s ok (%02x %02x ...)\n", mip, fmt_name(p->fmt),
             want_raw[0], bpt(c) > 1 ? want_raw[1] : 0);
   }

   /* Read the same texels back through the same view, with nothing touching
    * the image in between.  The copy above has already shown the bits that the
    * store put there, so this says whether a read of that image sees them: it
    * separates a wrong read from a wrong write. */
   VkBuffer ssbo2;
   VkDeviceMemory mem2;
   uint32_t *sp2;
   host_buffer(nt * words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo2,
               &mem2, (void **)&sp2);
   cb = begin();
   barrier(cb, im, mip, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
   dispatch(cb, slot, view, ssbo2, w, h, words, 0);
   end_submit(cb);

   size_t rbad = 0, rfirst = 0;
   for (size_t i = 0; i < nt * words; i++)
      if (sp2[i] != sp[i]) {
         if (!rbad)
            rfirst = i / words;
         rbad++;
      }
   if (rbad) {
      printf("  mip%u reload %-20s FAIL %zu/%zu words\n", mip,
             fmt_name(p->fmt), rbad, nt * words);
      printf("      texel %zu stored ", rfirst);
      for (uint32_t i = 0; i < words; i++)
         printf(" %08x", sp[rfirst * words + i]);
      printf("  read ");
      for (uint32_t i = 0; i < words; i++)
         printf(" %08x", sp2[rfirst * words + i]);
      printf("\n");
   } else {
      printf("  mip%u reload %-20s ok\n", mip, fmt_name(p->fmt));
   }
   free_host_buffer(ssbo2, mem2);

   vkDestroyImageView(device, view, NULL);
   free_host_buffer(ssbo, mem);
   free_host_buffer(out, outm);
   free(want_raw);
   return bad ? 1 : 0;
}

/* cross: write through one member of the list, read through another.  What
 * ends up in memory is defined by A's format and what the read must report by
 * B's, so the comparison is defined although the two views disagree about what
 * the texel means; only barriers separate the accesses.  This is the shape a
 * D3D client uses: create with a typeless base, write through one typed view,
 * sample through another. */
static int
phase_cross(const struct rt_case *c, const struct peer *a,
            const struct peer *b, VkImage im, uint32_t mip, uint32_t w,
            uint32_t h, uint32_t *seed)
{
   if (!storage_ok(a->fmt) || !storage_ok(b->fmt))
      return 0;

   uint32_t wa = peer_words(c, a), wb = peer_words(c, b);
   size_t nt = (size_t)w * h;
   uint8_t *raw = malloc(nt * bpt(c));
   VkBuffer sin, sout;
   VkDeviceMemory min_, mout;
   uint32_t *pin, *pout;
   host_buffer(nt * wa * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &sin, &min_,
               (void **)&pin);
   host_buffer(nt * wb * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &sout, &mout,
               (void **)&pout);

   for (size_t t = 0; t < nt; t++) {
      uint32_t wv[MAX_WORDS];
      fill_words(c, a, wv, seed);
      for (uint32_t i = 0; i < wa; i++)
         pin[t * wa + i] = wv[i];
      expected_store(c, a, wv, raw + t * bpt(c));
   }

   VkImageView va = make_view(im, a->fmt, mip);
   VkImageView vb = make_view(im, b->fmt, mip);

   /* Two submissions: turnip flushes the CCU at the end of a command buffer, so
    * this rules out an in-submit visibility hole for the load below. */
   VkCommandBuffer cb = begin();
   barrier(cb, im, mip, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT);
   dispatch(cb, slot_of(a->fmt), va, sin, w, h, wa, 1);
   end_submit(cb);

   cb = begin();
   barrier(cb, im, mip, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
   dispatch(cb, slot_of(b->fmt), vb, sout, w, h, wb, 0);
   end_submit(cb);

   size_t bad = 0, first_t = 0;
   uint32_t got[MAX_WORDS] = {0}, want[MAX_WORDS] = {0};
   for (size_t t = 0; t < nt; t++) {
      expected_load(c, b, raw, t, want);
      for (uint32_t i = 0; i < wb; i++) {
         if (pout[t * wb + i] != want[i]) {
            if (!bad) {
               first_t = t;
               memcpy(got, pout + t * wb, wb * 4);
            }
            bad++;
            break;
         }
      }
   }
   printf("  mip%u cross %s->%-16s %s\n", mip, fmt_name(a->fmt),
          fmt_name(b->fmt), bad ? "FAIL" : "ok");
   if (bad) {
      expected_load(c, b, raw, first_t, want);
      printf("      texel %zu raw  ", first_t);
      for (uint32_t i = 0; i < c->chan; i++)
         printf(" %08x", raw_lane(raw, first_t, i, c));
      printf("  read ");
      for (uint32_t i = 0; i < wb; i++)
         printf(" %08x", got[i]);
      printf("  want ");
      for (uint32_t i = 0; i < wb; i++)
         printf(" %08x", want[i]);
      printf("  (%zu/%zu texels)\n", bad, nt);
   }

   vkDestroyImageView(device, va, NULL);
   vkDestroyImageView(device, vb, NULL);
   free_host_buffer(sin, min_);
   free_host_buffer(sout, mout);
   free(raw);
   return bad ? 1 : 0;
}

/* Does vkCmdClearColorImage on these bases take VkClearColorValue::uint32? */
static int
clear_as_uint(VkFormat f)
{
   switch (f) {
   case VK_FORMAT_R16_UINT:
   case VK_FORMAT_R16G16_UINT:
   case VK_FORMAT_R16G16B16A16_UINT:
   case VK_FORMAT_R32_UINT:
   case VK_FORMAT_R32G32_UINT:
   case VK_FORMAT_R32G32B32A32_UINT:
      return 1;
   default:
      return 0;
   }
}

/* clear: vkCmdClearColorImage through the base format, then a texture read
 * through a list member.  A clear is the driver's own bookkeeping - on a UBWC
 * image it writes the metadata too - so this is the same cross-format read
 * without the copy path in front of it.  Every texel gets one colour; the copy
 * readback first shows the bits the clear really left there, the load then says
 * whether a float view reads them. */
static int
phase_clear(const struct rt_case *c, const struct peer *p, VkImage im,
            uint32_t mip, uint32_t w, uint32_t h, uint32_t *seed)
{
   if (!clear_as_uint(c->base) || !storage_ok(p->fmt))
      return 0;

   uint32_t words = peer_words(c, p);
   size_t nt = (size_t)w * h;
   uint8_t *raw = malloc(nt * bpt(c));
   VkClearColorValue cc = {};
   for (uint32_t l = 0; l < c->chan; l++) {
      uint32_t v = c->lane_bits == 16 ? (lcg(seed) & 0xffffu) : lcg(seed);
      /* Keep the bits in the range whose float interpretation the probe can
       * predict: no half subnormals, no float infinities. */
      if (c->lane_bits == 16)
         v = normal16(v);
      else if (p->kind == K_F32)
         v = normal32(v);
      cc.uint32[l] = v;
      for (size_t t = 0; t < nt; t++)
         put_lane(raw, t, l, c, v);
   }

   VkBuffer out, ssbo;
   VkDeviceMemory outm, mem;
   uint8_t *op;
   uint32_t *sp;
   host_buffer(nt * bpt(c), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &out, &outm,
               (void **)&op);
   host_buffer(nt * words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo, &mem,
               (void **)&sp);

   VkImageSubresourceRange rng = {
      VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1,
   };
   VkImageView view = make_view(im, p->fmt, mip);
   VkCommandBuffer cb = begin();
   barrier(cb, im, mip, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
   vkCmdClearColorImage(cb, im, VK_IMAGE_LAYOUT_GENERAL, &cc, 1, &rng);
   end_submit(cb);

   /* Both readers in a second command buffer, after the clear's own flush. */
   cb = begin();
   barrier(cb, im, mip, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   copy_i2b(cb, im, mip, out, w, h);
   barrier(cb, im, mip, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT);
   dispatch(cb, slot_of(p->fmt), view, ssbo, w, h, words, 0);
   end_submit(cb);

   size_t cbad = 0, lbad = 0, first_t = 0;
   for (size_t b = 0; b < nt * bpt(c); b++)
      if (op[b] != raw[b])
         cbad++;
   uint32_t want[MAX_WORDS];
   for (size_t t = 0; t < nt; t++) {
      expected_load(c, p, raw, t, want);
      for (uint32_t i = 0; i < words; i++)
         if (sp[t * words + i] != want[i]) {
            if (!lbad)
               first_t = t;
            lbad++;
            break;
         }
   }
   printf("  mip%u clear %-19s copy %s, load %s\n", mip, fmt_name(p->fmt),
          cbad ? "FAIL" : "ok", lbad ? "FAIL" : "ok");
   if (lbad) {
      expected_load(c, p, raw, first_t, want);
      printf("      texel %zu cleared to ", first_t);
      for (uint32_t i = 0; i < c->chan; i++)
         printf(" %08x", raw_lane(raw, first_t, i, c));
      printf("  read ");
      for (uint32_t i = 0; i < words; i++)
         printf(" %08x", sp[first_t * words + i]);
      printf("  want ");
      for (uint32_t i = 0; i < words; i++)
         printf(" %08x", want[i]);
      printf("  (%zu/%zu texels)\n", lbad, nt);
   }

   vkDestroyImageView(device, view, NULL);
   free_host_buffer(out, outm);
   free_host_buffer(ssbo, mem);
   free(raw);
   return (cbad || lbad) ? 1 : 0;
}

/* vkFormatName is not in the loader: keep a small table for the formats here. */
static const char *
fmt_name(VkFormat f)
{
   for (uint32_t i = 0; i < NSLOTS; i++)
      if (slot_fmt[i] == f)
         return slot_name[i];
   switch (f) {
   case VK_FORMAT_R16_UNORM:
      return "R16_UNORM";
   case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      return "A2B10G10R10_UNORM";
   default:
      return "other";
   }
}

int
main(int argc, char **argv)
{
   /* A second shape to say whether a result is about the format pair or about
    * the number of UBWC blocks: ./probe 8x8, ./probe 512x256. */
   if (argc > 1) {
      unsigned w = 0, h = 0;
      if (sscanf(argv[1], "%ux%u", &w, &h) != 2 || w < 2 || h < 2) {
         fprintf(stderr, "usage: %s [WxH, W and H >= 2]\n", argv[0]);
         return 2;
      }
      W0 = w;
      H0 = h;
   }
   printf("shape %ux%u, %u mips\n", W0, H0, MIPS);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t n = 1;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, &phys));

   uint32_t qn;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties qprops[8];
   qn = 8;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qprops);
   for (uint32_t i = 0; i < qn; i++)
      if (qprops[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
         queue_family = i;
         break;
      }

   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = queue_family,
      .queueCount = 1,
   };
   float pf = 1.0f;
   qci.pQueuePriorities = &pf;
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(phys, &dci, NULL, &device));
   vkGetDeviceQueue(device, queue_family, 0, &queue);

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = queue_family,
   };
   CHECK(vkCreateCommandPool(device, &cpi, NULL, &pool));

   VkDescriptorSetLayoutBinding bindings[NSLOTS + 1];
   for (uint32_t i = 0; i < NSLOTS; i++)
      bindings[i] = (VkDescriptorSetLayoutBinding){
         .binding = i,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      };
   bindings[NSLOTS] = (VkDescriptorSetLayoutBinding){
      .binding = 20,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   VkDescriptorSetLayoutCreateInfo slci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = NSLOTS + 1,
      .pBindings = bindings,
   };
   CHECK(vkCreateDescriptorSetLayout(device, &slci, NULL, &set_layout));

   VkDescriptorPoolSize ps[2] = {
      {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, NSLOTS * 64},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64},
   };
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 64,
      .poolSizeCount = 2,
      .pPoolSizes = ps,
   };
   CHECK(vkCreateDescriptorPool(device, &dpci, NULL, &desc_pool));

   /* Every slot gets a small image of its own format, so the descriptors the
    * shader does not read are still well typed. */
   VkDeviceSize dsize = 0;
   uint32_t dt = find_memory(0xffffffff, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   for (uint32_t i = 0; i < NSLOTS; i++) {
      slot_img[i] = make_image(slot_fmt[i], NULL, 0, 1, &dsize);
      slot_mem[i] = bind(dsize, dt, VK_NULL_HANDLE, slot_img[i]);
      slot_view[i] = make_view(slot_img[i], slot_fmt[i], 0);
   }

   VkShaderModuleCreateInfo smci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(a740_ubwc_list_roundtrip_spv),
      .pCode = a740_ubwc_list_roundtrip_spv,
   };
   VkShaderModule module;
   CHECK(vkCreateShaderModule(device, &smci, NULL, &module));

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .offset = 0,
      .size = 20,
   };
   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &set_layout,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   };
   CHECK(vkCreatePipelineLayout(device, &plci, NULL, &pipe_layout));

   VkComputePipelineCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = module,
                .pName = "main"},
      .layout = pipe_layout,
   };
   CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));

   int fails = 0;
   uint32_t seed = 0x1234567u;
   for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct rt_case *c = &cases[i];

      /* One descriptor set per dispatch, recycled per case. */
      CHECK(vkResetDescriptorPool(device, desc_pool, 0));

      /* The control is the same base format without MUTABLE_FORMAT and
       * without a list: the layout a client gets today - same UBWC class, no
       * cross-format views.  Equal allocation sizes mean the list image kept
       * that layout. */
      VkDeviceSize s_list, s_ctl;
      VkImage list_im = make_image(c->base, c->list, c->nlist, MIPS, &s_list);
      VkImage ctl_im = make_image(c->base, NULL, 0, MIPS, &s_ctl);
      uint32_t mt = find_memory(0xffffffff, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      VkDeviceMemory m_list = bind(s_list, mt, VK_NULL_HANDLE, list_im);
      VkDeviceMemory m_ctl = bind(s_ctl, mt, VK_NULL_HANDLE, ctl_im);

      printf("%-28s memreq list=0x%llx control=0x%llx  %s\n", c->name,
             (unsigned long long)s_list, (unsigned long long)s_ctl,
             s_list == s_ctl
                ? "list keeps the control layout"
                : s_list > s_ctl ? "list larger than control"
                                 : "list lost UBWC metadata");

      for (uint32_t mip = 0; mip < MIPS; mip++) {
         uint32_t w = W0 >> mip, h = H0 >> mip;
         uint8_t *pattern = malloc((size_t)w * h * bpt(c));
         int has_f16 = 0, has_f32 = 0;
         for (uint32_t j = 0; j < c->npeers; j++) {
            has_f16 |= c->peers[j].kind == K_F16;
            has_f32 |= c->peers[j].kind == K_F32;
         }
         for (size_t t = 0; t < (size_t)w * h; t++)
            for (uint32_t l = 0; l < c->chan; l++) {
               uint32_t r = lcg(&seed);
               if (has_f16 && c->lane_bits == 16)
                  r = normal16(r);
               else if (has_f32 && c->lane_bits == 32)
                  r = normal32(r);
               put_lane(pattern, t, l, c, r);
            }

         fails += phase_raw(c, list_im, ctl_im, mip, w, h, pattern);
         for (uint32_t j = 0; j < c->npeers; j++)
            fails += phase_load(c, &c->peers[j], list_im, mip, w, h, pattern);
         for (uint32_t j = 0; j < c->npeers; j++)
            fails += phase_store(c, &c->peers[j], list_im, mip, w, h, &seed);
         for (uint32_t j = 0; j < c->npeers; j++)
            for (uint32_t k = 0; k < c->npeers; k++)
               if (j != k)
                  fails += phase_cross(c, &c->peers[j], &c->peers[k], list_im,
                                       mip, w, h, &seed);
         for (uint32_t j = 0; j < c->npeers; j++)
            fails += phase_clear(c, &c->peers[j], list_im, mip, w, h, &seed);
         free(pattern);
      }

      vkDestroyImage(device, list_im, NULL);
      vkDestroyImage(device, ctl_im, NULL);
      vkFreeMemory(device, m_list, NULL);
      vkFreeMemory(device, m_ctl, NULL);
   }

   printf("%s: %d failing phase(s)\n", fails ? "RESULT: FAIL" : "RESULT: PASS",
          fails);
   return fails ? 1 : 0;
}
