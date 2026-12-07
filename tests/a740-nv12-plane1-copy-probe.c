/*
 * NV12 plane-1 copy probe: does vkCmdCopyImage() decide a multi-planar copy from
 * the plane it is copying?
 *
 * The safety review (docs/a740-safety-review-2026-12-07.md, "Recorded and not yet
 * verified") carries one concrete, checkable claim against patch 0018: an NV12
 * plane-1 pair that went through a staging buffer before 0018 and now gets
 * reinterpreted across tile classes.  Two facts decide whether that is reachable,
 * and both are per-plane:
 *
 *   1. tu_copy_image_format_info_init() (tu_clear_blit.cc) reads src_image->layout[0]
 *      and dst_image->layout[0] for tile_mode, is_mutable and ubwc, and cpp through
 *      image_is_r8g8().  Every other user of an image layout in that file -
 *      tu_image_view_copy(), the staging params, the CPU path - indexes the plane:
 *      &image->layout[tu6_plane_index(image->vk.format, aspect_mask)].  For a
 *      two-plane NV12 the copy of plane 1 is therefore classified by plane 0's
 *      geometry: cpp 1 instead of 2, and plane 0's compression.
 *   2. fdl6_layout_image() demotes a plane to TILE6_LINEAR once that plane's own
 *      width0 falls under the 16-texel linear fallback threshold (fd6_layout.c:152-167).
 *      NV12 plane 1 is half width, so a size exists where plane 0 is still tiled and
 *      plane 1 is already linear.
 *
 * How to reach that size was the probe's first finding, and it came from the
 * validation layer rather than the driver: multi-planar images cannot have mipmaps
 * at all (VUID-VkImageCreateInfo-format-06410, "if the image format is one of the
 * formats that require a sampler Y'CbCr conversion, mipLevels must be 1"), so the
 * plane widths can only be moved by the image extent.  Setting the extent to 16x16
 * does it: plane 0 is 16 wide, which is at the threshold and stays tiled, and
 * plane 1 is 8 wide, which is below it and is linear.  The other side of the copy is
 * then given its own extent - a 64x64 R8G8 or R16 image is tiled at every level - so
 * a row can put a linear plane and a tiled image in one copy, which is the pair the
 * claim is about.
 *
 * Formats follow the Vulkan compatibility table for planes: plane 1 (R8G8-sized)
 * with R8G8_UNORM and with R16_UNORM, plane 0 (R8-sized) with R8_UNORM, plus
 * NV12 -> NV12 as the no-reinterpretation control and a MUTABLE NV12 as the shape a
 * D3D translator produces.  R16_UNORM is the row that can actually flip a decision:
 * it is cpp 2 like plane 1, so only the r8g8 rule stands between it and the
 * reinterpret branch, and it is not an r8g8 format.
 *
 * What decides a row is byte equality, not a log line: a Vulkan copy within one size
 * class reproduces the texel bits, so a wrong format or a wrong tile class shows up
 * as bytes in the wrong place.  Every row also reads its source back, which
 * separates "the fill never reached that plane" from "the copy moved it wrong".
 *
 * The layer caught a second defect of this probe before it measured anything:
 * VK_IMAGE_LAYOUT_GENERAL is not a legal initialLayout (VUID-VkImageCreateInfo-
 * initialLayout-00993 allows UNDEFINED, PREINITIALIZED and ZERO_INITIALIZED only), and
 * with it rejected the rows ran on images the driver had been told nothing about.  So
 * each row creates its images UNDEFINED, transitions every plane of every image to
 * GENERAL once - one barrier with one entry per plane, since a multi-planar image has
 * no "all planes" aspect in this header - and then works in GENERAL throughout, which
 * is the only layout besides CONVERSION_OPTIMAL a multi-planar image may hold while it
 * is used.  A transfer-to-transfer barrier sits between the commands, so no row depends
 * on this driver flushing at the right moment - and that barrier is where the third
 * defect was, one no layer reports: the first version called vkCmdPipelineBarrier with
 * zero barrier structs, which is an execution dependency with no availability
 * operation, so nothing the previous command wrote was made visible.  It reported 21 of
 * 21 rows as a mismatch, with a byte count that matched what a random comparison would
 * hit (2048 bytes, 8 accidental matches), which is how it was recognised as the harness
 * rather than the driver.
 *
 * Baseline-first: read the out/stock27 run before blaming or clearing the patch line.
 *
 * Env:
 *   NVP_VERBOSE=1   dump the first differing byte offset of each failing row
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
         exit(1);                                                            \
      }                                                                      \
   } while (0)

/* The threshold of fdl_linear_fallback_threshold_texels(): a plane whose own width0
 * is below this is TILE6_LINEAR.
 */
#define LINEAR_FALLBACK_TEXELS 16

static int verbose;

static VkInstance instance = VK_NULL_HANDLE;
static VkPhysicalDevice phys_dev = VK_NULL_HANDLE;
static VkDevice device = VK_NULL_HANDLE;
static VkQueue queue = VK_NULL_HANDLE;
static uint32_t queue_family = UINT32_MAX;

static uint32_t
find_memory_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties props;
   vkGetPhysicalDeviceMemoryProperties(phys_dev, &props);

   for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (props.memoryTypes[i].propertyFlags & want) == want)
         return i;
   }

   fprintf(stderr, "FATAL no memory type bits=0x%x\n", bits);
   exit(1);
}

static uint8_t
pattern_byte(uint64_t i)
{
   /* Odd multiplier, non-zero start, and a term that mixes in the row index: a run of
    * equal bytes, or a copy that is only off by a whole row, still shows up.
    */
   return (uint8_t)((i * 37u + 11u) ^ (i >> 3));
}

struct HostBuffer {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
   VkDeviceSize size;
};

static void
create_host_buffer(struct HostBuffer *hb, VkDeviceSize size)
{
   memset(hb, 0, sizeof(*hb));
   hb->size = size;

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(device, &bci, NULL, &hb->buf));

   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(device, hb->buf, &mr);

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mr.size,
      .memoryTypeIndex = find_memory_type(
         mr.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   CHECK(vkAllocateMemory(device, &mai, NULL, &hb->mem));
   CHECK(vkBindBufferMemory(device, hb->buf, hb->mem, 0));
   CHECK(vkMapMemory(device, hb->mem, 0, size, 0, &hb->map));
}

static void
destroy_host_buffer(struct HostBuffer *hb)
{
   if (hb->map)
      vkUnmapMemory(device, hb->mem);
   if (hb->buf)
      vkDestroyBuffer(device, hb->buf, NULL);
   if (hb->mem)
      vkFreeMemory(device, hb->mem, NULL);
   memset(hb, 0, sizeof(*hb));
}

struct Img {
   VkImage img;
   VkDeviceMemory mem;
   VkFormat fmt;
   uint32_t w, h;
   VkDeviceSize size;
};

static VkResult
create_image(struct Img *im, VkFormat fmt, uint32_t w, uint32_t h, bool mutable_fmt)
{
   memset(im, 0, sizeof(*im));
   im->fmt = fmt;

   /* A mutable multi-planar image's list holds one format per plane: R8 for plane 0,
    * R8G8 for plane 1.  For a single-plane image the list is simply unused.
    */
   static const VkFormat view_formats[] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM };
   VkImageFormatListCreateInfo list = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .viewFormatCount = 2,
      .pViewFormats = view_formats,
   };

   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = mutable_fmt ? &list : NULL,
      .flags = mutable_fmt ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = { w, h, 1 },
      /* mipLevels 1 always: a multi-planar image may not have more, and a second
       * level would add nothing this probe can read back identically on both arms.
       */
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      /* UNDEFINED here; to_general() below does the transition, because GENERAL is not
       * a legal initialLayout.
       */
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };

   VkResult r = vkCreateImage(device, &ici, NULL, &im->img);
   if (r != VK_SUCCESS)
      return r;

   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(device, im->img, &mr);
   im->size = mr.size;

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mr.size,
      .memoryTypeIndex = find_memory_type(
         mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   r = vkAllocateMemory(device, &mai, NULL, &im->mem);
   if (r != VK_SUCCESS) {
      vkDestroyImage(device, im->img, NULL);
      memset(im, 0, sizeof(*im));
      return r;
   }

   CHECK(vkBindImageMemory(device, im->img, im->mem, 0));
   im->w = w;
   im->h = h;
   return VK_SUCCESS;
}

static void
destroy_image(struct Img *im)
{
   if (im->img)
      vkDestroyImage(device, im->img, NULL);
   if (im->mem)
      vkFreeMemory(device, im->mem, NULL);
   memset(im, 0, sizeof(*im));
}

/* A barrier between the commands of a row.  The VkMemoryBarrier is not decoration:
 * with zero barrier structs this call would be an execution dependency only, so the
 * write of one command would never be made available to the read of the next, which is
 * the instrument defect that made the first version of this probe report every row as
 * a mismatch.
 */
static void
barrier_transfer(VkCommandBuffer cb)
{
   const VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
   };

   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}

/* UNDEFINED -> GENERAL, one barrier entry per aspect: this header has no single
 * "every plane" aspect, so a multi-planar image is transitioned plane by plane.
 */
static void
to_general(VkCommandBuffer cb, VkImage img, const VkImageAspectFlags *aspects,
           uint32_t count)
{
   VkImageMemoryBarrier b[2];
   if (count > 2)
      count = 2;

   for (uint32_t i = 0; i < count; i++) {
      b[i] = (VkImageMemoryBarrier){
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = 0,
         .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .newLayout = VK_IMAGE_LAYOUT_GENERAL,
         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
         .image = img,
         .subresourceRange = {
            .aspectMask = aspects[i],
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
         },
      };
   }

   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, count,
                        b);
}

static uint32_t
bpp_of(VkFormat fmt)
{
   switch (fmt) {
   case VK_FORMAT_R8_UNORM:
      return 1;
   case VK_FORMAT_R8G8_UNORM:
   case VK_FORMAT_R16_UNORM:
      return 2;
   case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
      return 0; /* set from the plane */
   default:
      return 0;
   }
}

struct Row {
   const char *name;
   uint32_t w, h;      /* the NV12 extent */
   uint32_t plane;     /* which NV12 plane the copy addresses */
   VkFormat other;     /* single-plane side, or NV12 for the plane-to-plane row */
   bool big_other;     /* give the single-plane side its own 64x64 extent, so it stays
                          tiled while a narrow NV12 plane is not */
   bool mutable_nv12;
   bool reverse;       /* false: NV12 -> other, true: other -> NV12 */
};

static uint32_t
plane_dim(uint32_t plane, uint32_t dim)
{
   /* VK_FORMAT_G8_B8R8_2PLANE_420_UNORM: plane 1 is half in each direction. */
   return plane ? dim / 2 : dim;
}

static const char *
fmt_str(VkFormat f)
{
   if (f == VK_FORMAT_G8_B8R8_2PLANE_420_UNORM)
      return "NV12";
   switch (f) {
   case VK_FORMAT_R8_UNORM:
      return "R8";
   case VK_FORMAT_R8G8_UNORM:
      return "R8G8";
   case VK_FORMAT_R16_UNORM:
      return "R16";
   default:
      return "?";
   }
}

/* Runs one row: 0 pass, 1 fail, 2 skip. */
static int
run_row(const struct Row *row)
{
   const VkFormat NV12 = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   const bool to_nv12 = row->other == NV12;

   const uint32_t pw = plane_dim(row->plane, row->w);
   const uint32_t ph = plane_dim(row->plane, row->h);
   const uint32_t pbpp = row->plane ? 2 : 1; /* plane 1 is R8G8-sized */

   /* The single-plane side: the plane's texel dimensions, unless the row asks for a
    * fixed 64x64 so that image keeps its tiles.
    */
   const uint32_t ow = row->big_other ? 64 : pw;
   const uint32_t oh = row->big_other ? 64 : ph;
   const uint32_t obpp = to_nv12 ? pbpp : bpp_of(row->other);

   if (pw == 0 || ph == 0 || obpp == 0)
      return 2;

   /* The copied byte count is the NV12 plane's; the other image only has to be big
    * enough to hold it.
    */
   const VkDeviceSize bytes = (VkDeviceSize)pw * ph * pbpp;
   if ((VkDeviceSize)ow * oh * obpp < bytes)
      return 2;

   const uint64_t seed = (uint64_t) row->plane * 3 + (row->reverse ? 131 : 0) +
                         (uint64_t) row->w * 7;

   struct Img nv12_a = { 0 }, nv12_b = { 0 }, single = { 0 };
   struct HostBuffer src, dst, src_rb;

   VkResult r = create_image(&nv12_a, NV12, row->w, row->h, row->mutable_nv12);
   if (r != VK_SUCCESS) {
      printf("ROW %-24s SKIP nv12 create -> %d\n", row->name, (int) r);
      return 2;
   }
   if (to_nv12) {
      r = create_image(&nv12_b, NV12, row->w, row->h, row->mutable_nv12);
      if (r != VK_SUCCESS) {
         destroy_image(&nv12_a);
         printf("ROW %-24s SKIP nv12 (b) create -> %d\n", row->name, (int) r);
         return 2;
      }
   } else {
      r = create_image(&single, row->other, ow, oh, false);
      if (r != VK_SUCCESS) {
         destroy_image(&nv12_a);
         printf("ROW %-24s SKIP %s create -> %d\n", row->name, fmt_str(row->other),
                (int) r);
         return 2;
      }
   }

   create_host_buffer(&src, bytes);
   create_host_buffer(&dst, bytes);
   create_host_buffer(&src_rb, bytes);

   uint8_t *src_bytes = src.map;
   for (VkDeviceSize i = 0; i < bytes; i++)
      src_bytes[i] = pattern_byte(i + seed);
   memset(dst.map, 0, bytes);
   memset(src_rb.map, 0, bytes);

   VkCommandPool pool;
   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = queue_family },
                             NULL, &pool));
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &cb));
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));

   const VkImageAspectFlags plane_aspect[2] = { VK_IMAGE_ASPECT_PLANE_0_BIT,
                                                VK_IMAGE_ASPECT_PLANE_1_BIT };
   const VkImageAspectFlags colour_aspect[1] = { VK_IMAGE_ASPECT_COLOR_BIT };

   /* Every image enters GENERAL before anything touches it: created UNDEFINED, which
    * is all VUID-VkImageCreateInfo-initialLayout-00993 allows, and a multi-planar
    * image is transitioned one plane per barrier entry.
    */
   to_general(cb, nv12_a.img, plane_aspect, 2);
   if (nv12_b.img)
      to_general(cb, nv12_b.img, plane_aspect, 2);
   if (single.img)
      to_general(cb, single.img, colour_aspect, 1);
   barrier_transfer(cb);

   /* Which image is the source of the copy, and how each side's subresource is
    * addressed.  The NV12 side always carries the plane aspect.
    */
   struct Img *src_img = row->reverse ? (to_nv12 ? &nv12_b : &single) : &nv12_a;
   struct Img *dst_img = row->reverse ? &nv12_a : (to_nv12 ? &nv12_b : &single);
   const VkImageAspectFlags src_aspect =
      row->reverse ? VK_IMAGE_ASPECT_COLOR_BIT : plane_aspect[row->plane];
   const VkImageAspectFlags dst_aspect =
      row->reverse ? plane_aspect[row->plane]
                   : (to_nv12 ? plane_aspect[row->plane] : VK_IMAGE_ASPECT_COLOR_BIT);

   /* 1. fill the source with the pattern */
   vkCmdCopyBufferToImage(cb, src.buf, src_img->img, VK_IMAGE_LAYOUT_GENERAL, 1,
                          &(VkBufferImageCopy){
                             .bufferOffset = 0,
                             .bufferRowLength = pw,
                             .bufferImageHeight = ph,
                             .imageSubresource =
                                {
                                   .aspectMask = src_aspect,
                                   .mipLevel = 0,
                                   .baseArrayLayer = 0,
                                   .layerCount = 1,
                                },
                             .imageOffset = { 0, 0, 0 },
                             .imageExtent = { pw, ph, 1 },
                          });
   barrier_transfer(cb);

   /* 2. the copy under test */
   vkCmdCopyImage(cb, src_img->img, VK_IMAGE_LAYOUT_GENERAL, dst_img->img,
                  VK_IMAGE_LAYOUT_GENERAL, 1,
                  &(VkImageCopy){
                     .srcSubresource =
                        {
                           .aspectMask = src_aspect,
                           .mipLevel = 0,
                           .baseArrayLayer = 0,
                           .layerCount = 1,
                        },
                     .srcOffset = { 0, 0, 0 },
                     .dstSubresource =
                        {
                           .aspectMask = dst_aspect,
                           .mipLevel = 0,
                           .baseArrayLayer = 0,
                           .layerCount = 1,
                        },
                     .dstOffset = { 0, 0, 0 },
                     .extent = { pw, ph, 1 },
                  });
   barrier_transfer(cb);

   /* 3. read the destination back */
   vkCmdCopyImageToBuffer(cb, dst_img->img, VK_IMAGE_LAYOUT_GENERAL, dst.buf, 1,
                          &(VkBufferImageCopy){
                             .bufferOffset = 0,
                             .bufferRowLength = pw,
                             .bufferImageHeight = ph,
                             .imageSubresource =
                                {
                                   .aspectMask = dst_aspect,
                                   .mipLevel = 0,
                                   .baseArrayLayer = 0,
                                   .layerCount = 1,
                                },
                             .imageOffset = { 0, 0, 0 },
                             .imageExtent = { pw, ph, 1 },
                          });
   barrier_transfer(cb);

   /* 4. and the source: if this one is wrong then the fill or the readback is wrong,
    *    and the destination row would be a verdict about the wrong thing.
    */
   vkCmdCopyImageToBuffer(cb, src_img->img, VK_IMAGE_LAYOUT_GENERAL, src_rb.buf, 1,
                          &(VkBufferImageCopy){
                             .bufferOffset = 0,
                             .bufferRowLength = pw,
                             .bufferImageHeight = ph,
                             .imageSubresource =
                                {
                                   .aspectMask = src_aspect,
                                   .mipLevel = 0,
                                   .baseArrayLayer = 0,
                                   .layerCount = 1,
                                },
                             .imageOffset = { 0, 0, 0 },
                             .imageExtent = { pw, ph, 1 },
                          });

   CHECK(vkEndCommandBuffer(cb));
   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   VkDeviceSize dst_bad = 0, src_bad = 0, dst_first = 0;
   for (VkDeviceSize i = 0; i < bytes; i++) {
      const uint8_t want = pattern_byte(i + seed);
      if (((uint8_t *) dst.map)[i] != want) {
         if (dst_bad == 0)
            dst_first = i;
         dst_bad++;
      }
      if (((uint8_t *) src_rb.map)[i] != want)
         src_bad++;
   }

   /* The expected class of each plane, from the 16-texel rule.  A label, not a
    * verdict: the byte count is the verdict.
    */
   const bool p0_tiled = plane_dim(0, row->w) >= LINEAR_FALLBACK_TEXELS;
   const bool p1_tiled = plane_dim(1, row->w) >= LINEAR_FALLBACK_TEXELS;
   const bool other_tiled = ow >= LINEAR_FALLBACK_TEXELS;

   printf("ROW %-24s %-4s->%-4s plane=%u %ux%u other=%ux%u dir=%-3s src_rb=%s "
          "dst=%-4s class nv12 p0:%c p1:%c other:%c memreq=%llu%s\n",
          row->name, fmt_str(row->reverse ? row->other : NV12),
          fmt_str(row->reverse ? NV12 : row->other), row->plane, pw, ph, ow, oh,
          row->reverse ? "in" : "out", src_bad ? "DIFF" : "OK",
          dst_bad ? "DIFF" : "OK", p0_tiled ? 'T' : 'L', p1_tiled ? 'T' : 'L',
          other_tiled ? 'T' : 'L', (unsigned long long) nv12_a.size,
          row->mutable_nv12 ? " mutable" : "");

   if (verbose && (dst_bad || src_bad)) {
      printf("     dst first=%llu of %llu bytes (%llu bad), src bad=%llu\n",
             (unsigned long long) dst_first, (unsigned long long) bytes,
             (unsigned long long) dst_bad, (unsigned long long) src_bad);
   }

   vkDestroyCommandPool(device, pool, NULL);
   destroy_host_buffer(&src);
   destroy_host_buffer(&dst);
   destroy_host_buffer(&src_rb);
   destroy_image(&nv12_a);
   destroy_image(&nv12_b);
   destroy_image(&single);
   return (dst_bad || src_bad) ? 1 : 0;
}

int
main(void)
{
   if (getenv("NVP_VERBOSE") && *getenv("NVP_VERBOSE"))
      verbose = 1;

   const char *layers[] = { "VK_LAYER_KHRONOS_validation" };
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-nv12-plane1-copy-probe",
      /* 1.1: multi-planar formats and the plane aspects are core, so the probe asks
       * for no extension and the shape is the one every client gets.
       */
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   uint32_t n_avail = 0;
   vkEnumerateInstanceLayerProperties(&n_avail, NULL);
   if (n_avail) {
      VkLayerProperties *avail = calloc(n_avail, sizeof(*avail));
      vkEnumerateInstanceLayerProperties(&n_avail, avail);
      for (uint32_t i = 0; i < n_avail; i++) {
         if (strcmp(avail[i].layerName, layers[0]) == 0) {
            ici.enabledLayerCount = 1;
            ici.ppEnabledLayerNames = layers;
         }
      }
      free(avail);
   }
   if (!ici.enabledLayerCount)
      printf("NOTE validation layer not active\n");

   CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   if (!n) {
      fprintf(stderr, "FATAL no physical devices\n");
      return 1;
   }
   VkPhysicalDevice devs[8];
   if (n > 8)
      n = 8;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, devs));
   phys_dev = devs[0];
   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(phys_dev, &p);
      if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
         phys_dev = devs[i];
         break;
      }
   }

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys_dev, &qn, NULL);
   VkQueueFamilyProperties qp[16];
   if (qn > 16)
      qn = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(phys_dev, &qn, qp);
   for (uint32_t i = 0; i < qn; i++) {
      if (qp[i].queueFlags & VK_QUEUE_TRANSFER_BIT) {
         queue_family = i;
         break;
      }
   }
   if (queue_family == UINT32_MAX)
      queue_family = 0;

   const float prio = 1.0f;
   CHECK(vkCreateDevice(phys_dev,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .queueCreateInfoCount = 1,
                           .pQueueCreateInfos =
                              &(VkDeviceQueueCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                 .queueFamilyIndex = queue_family,
                                 .queueCount = 1,
                                 .pQueuePriorities = &prio,
                              } },
                        NULL, &device));
   vkGetDeviceQueue(device, queue_family, 0, &queue);

   const VkFormat NV12 = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   VkImageFormatProperties ifp;
   VkResult fr = vkGetPhysicalDeviceImageFormatProperties(
      phys_dev, NV12, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, &ifp);
   VkFormatProperties fp;
   vkGetPhysicalDeviceFormatProperties(phys_dev, NV12, &fp);
   printf("FORMAT NV12 image-props -> %d maxMips=%u fmtFeatures=0x%x\n", (int) fr,
          ifp.maxMipLevels, fp.optimalTilingFeatures);

   static const VkFormat R8G8 = VK_FORMAT_R8G8_UNORM;
   static const VkFormat R16 = VK_FORMAT_R16_UNORM;
   static const VkFormat R8 = VK_FORMAT_R8_UNORM;

   /* What the tiling decision costs in bytes.  An NV12 image with
    * MUTABLE_FORMAT_BIT is the one plane-1 shape whose layout the patch line changes:
    * upstream answers it with the linear tile, the line keeps it tiled, and the
    * difference is only visible as vkGetImageMemoryRequirements - both answers copy
    * correctly, as the rows below show.  The same difference also decides whether a
    * video plane is read tiled, which is the reason for the change; the number here is
    * the price side of it, per image, for the extents a client actually makes.
    */
   static const struct {
      uint32_t w, h;
   } sizes[] = { { 64, 64 }, { 320, 240 }, { 1280, 720 }, { 1920, 1080 }, { 3840, 2160 } };

   for (uint32_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      struct Img plain = { 0 }, mut = { 0 };
      VkResult r1 = create_image(&plain, NV12, sizes[i].w, sizes[i].h, false);
      VkResult r2 = create_image(&mut, NV12, sizes[i].w, sizes[i].h, true);
      if (r1 != VK_SUCCESS || r2 != VK_SUCCESS) {
         printf("MEMREQ NV12 %ux%u SKIP plain=%d mutable=%d\n", sizes[i].w,
                sizes[i].h, (int) r1, (int) r2);
      } else {
         const long long d = (long long) mut.size - (long long) plain.size;
         printf("MEMREQ NV12 %4ux%-4u immutable=%8llu mutable=%8llu delta=%+lld B (%+.1f%%)\n",
                sizes[i].w, sizes[i].h, (unsigned long long) plain.size,
                (unsigned long long) mut.size, d, 100.0 * (double) d / (double) plain.size);
      }
      destroy_image(&plain);
      destroy_image(&mut);
   }

   /* name, nv12 w, h, plane, other, big_other, mutable, reverse */
   static const struct Row rows[] = {
      /* Both planes tiled (plane 1 is >= 16 wide).  The behaviour a client has
       * always relied on, on both arms.
       */
      { "64-p1-r8g8", 64, 64, 1, R8G8, false, false, false },
      { "64-p1-r8g8-in", 64, 64, 1, R8G8, false, false, true },
      { "64-p1-r16", 64, 64, 1, R16, false, false, false },
      { "64-p1-r16-in", 64, 64, 1, R16, false, false, true },
      { "64-p0-r8", 64, 64, 0, R8, false, false, false },
      { "64-p0-r8-in", 64, 64, 0, R8, false, false, true },
      { "64-p1-nv12", 64, 64, 1, NV12, false, false, false },
      { "64-p0-nv12", 64, 64, 0, NV12, false, false, false },
      /* The class split: 16x16 NV12 has a 16-wide plane 0 (tiled) and an 8-wide
       * plane 1 (linear).  big_other keeps the single-plane side tiled, so the copy
       * straddles the two classes while plane 0's layout - the one the decision
       * ladder reads - still says "tiled".
       */
      { "16-p1-r8g8-T", 16, 16, 1, R8G8, true, false, false },
      { "16-p1-r8g8-T-in", 16, 16, 1, R8G8, true, false, true },
      { "16-p1-r16-T", 16, 16, 1, R16, true, false, false },
      { "16-p1-r16-T-in", 16, 16, 1, R16, true, false, true },
      /* same shapes with the other side narrow too: linear to linear, so nothing
       * straddles and a failure here would mean the plane addressing itself is wrong
       */
      { "16-p1-r8g8-L", 16, 16, 1, R8G8, false, false, false },
      { "16-p1-r16-L", 16, 16, 1, R16, false, false, false },
      /* plane 0 of the same image, which is the plane layout[0] does describe */
      { "16-p0-r8", 16, 16, 0, R8, true, false, false },
      { "16-p0-r8-in", 16, 16, 0, R8, true, false, true },
      /* 8x8: plane 0 itself is below the threshold, so the ladder's linear branch
       * fires for the right reason
       */
      { "8-p1-r8g8-T", 8, 8, 1, R8G8, true, false, false },
      /* the vkd3d shape: a mutable NV12, whose UBWC and tiling gate differs */
      { "mut-64-p1-r8g8", 64, 64, 1, R8G8, false, true, false },
      { "mut-16-p1-r8g8-T", 16, 16, 1, R8G8, true, true, false },
      { "mut-16-p1-r16-T", 16, 16, 1, R16, true, true, false },
      { "mut-16-p1-r16-T-in", 16, 16, 1, R16, true, true, true },
   };

   int pass = 0, fail = 0, skip = 0;
   for (uint32_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      int v = run_row(&rows[i]);
      if (v == 0)
         pass++;
      else if (v == 1)
         fail++;
      else
         skip++;
   }

   printf("SUMMARY pass=%d fail=%d skip=%d\n", pass, fail, skip);
   printf("RESULT: %s\n", fail ? "FAIL" : (skip ? "SKIP" : "PASS"));

   vkDestroyDevice(device, NULL);
   vkDestroyInstance(instance, NULL);
   return fail ? 1 : 0;
}
