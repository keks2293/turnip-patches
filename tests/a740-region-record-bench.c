/*
 * Record-path bench for the multi-region / multi-range transfer and clear commands.
 *
 * Why this exists.  The "hoist the invariant setup out of the region loop" family
 * (0036 copy_buffer, 0037 buffer<->image, 0040 image copy, 0041 blit, 0033 generic
 * clear of D32S8 ranges, 0047 generic clear of colour and depth ranges, 0039 slow
 * LRZ clear) removes register writes from the command stream: results/
 * region-hoists-p67.log shows one 16-region vkCmdCopyBuffer2 going from 48 A2D
 * setup writes to 18 with CP_BLIT unchanged.  Those patches carry packet counts and
 * byte-exact gates and no time, and the many-tile vehicle of a740-rp-bench cannot
 * price them because it issues no multi-region copy, blit or clear-range command at
 * all.  So the cost they remove is CPU time inside vkCmd* recording, which is what
 * this bench measures directly: reset, begin, N commands, end, no submit in the
 * timed window.  Same instrument (CLOCK_MONOTONIC_RAW, medians over cycles) that
 * found the fast-clear dirty write's -6 511 ns of record_ns in results/
 * rp-lrz-area.log, applied to the path that vehicle does not reach.
 *
 * Shape.  Seven families, each one a single vkCmd* call with RG_REGIONS regions,
 * issued RG_CMDS times per cycle, each call wrapped in its own accumulator so one
 * run prices all of them and says which family moved:
 *
 *   cb2     vkCmdCopyBuffer2              buffer -> buffer, RG_REGIONS disjoint
 *                                          regions of RG_SIZE bytes
 *   b2i     vkCmdCopyBufferToImage2       one row per region, like the regions probe
 *   i2b     vkCmdCopyImageToBuffer2       same rows, out of a second image
 *   icopy   vkCmdCopyImage2               straight copy, same format and extent
 *   blit    vkCmdBlitImage2               1:1 NEAREST blit, the direct path
 *   cclear  vkCmdClearColorImage          RG_REGIONS subresource ranges of one image
 *   dclear  vkCmdClearDepthStencilImage   RG_REGIONS ranges of a D32S8 image, which
 *                                         is also the path that clears LRZ (0039)
 *
 * RG_ONLY restricts the run to a comma list of those names, which is how a single
 * family is isolated when its gpu_ns is wanted on its own.
 *
 * Layouts are set up once and never change, so the recorded commands are legal to
 * submit repeatedly: each family writes only into a DST-layout image or buffer and
 * reads only from SRC-layout ones.  Nothing is read back - the five probes
 * a740-{copy-buffer,buffer-image,image-copy,blit}-regions-probe and
 * a740-image-clear-ranges-probe are what check bytes; this file measures time.
 *
 * Environment:
 *   RG_CYCLES   cycles per run (default 400)
 *   RG_CMDS     commands per family per cycle (default 4)
 *   RG_REGIONS  regions or ranges per command (default 16)
 *   RG_SIZE     bytes per buffer region (default 4096)
 *   RG_IMG_W    image width in texels (default 256)
 *   RG_IMG_H    image height in texels (default 256)
 *   RG_SUBMIT   1 = submit and wait after each cycle, so gpu_ns is reported too
 *               (default 1); 0 = record only, no GPU work at all
 *   RG_ONLY     comma list of families to run (default all seven)
 */

#define _GNU_SOURCE

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

#define MAX_(a, b) ((a) > (b) ? (a) : (b))

enum {
   FAM_CB2 = 0,
   FAM_B2I,
   FAM_I2B,
   FAM_ICOPY,
   FAM_BLIT,
   FAM_CCLEAR,
   FAM_DCLEAR,
   FAM_COUNT
};

struct Family {
   const char *name;
   /* Records one command of this family into cb. */
   void (*record)(VkCommandBuffer cb, void *arg);
   void *arg;
   bool enabled;
   /* per-cycle accumulators, indexed by cycle */
   uint64_t *acc;
};

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static uint32_t
env_u32(const char *name, uint32_t fallback)
{
   const char *value = getenv(name);
   if (!value || !*value)
      return fallback;
   char *end = NULL;
   unsigned long parsed = strtoul(value, &end, 10);
   if (end == value || *end || parsed == 0 || parsed > 1000000)
      return fallback;
   return (uint32_t) parsed;
}

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
   return x < y ? -1 : (x > y ? 1 : 0);
}

static uint64_t
percentile(const uint64_t *sorted, uint32_t n, unsigned p)
{
   if (!n)
      return 0;
   unsigned idx = (unsigned) ((double) p / 100.0 * (double) (n - 1) + 0.5);
   return sorted[idx < n ? idx : n - 1];
}

/* median/p5/p95/max of one metric over the cycles, on a copy so the caller keeps
 * its per-cycle order for pairing.
 */
static void
report(const char *name, const uint64_t *vals, uint32_t n)
{
   uint64_t *s = malloc(n * sizeof(*s));
   memcpy(s, vals, n * sizeof(*s));
   qsort(s, n, sizeof(*s), cmp_u64);
   printf("%-11s median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64
          " max=%" PRIu64 "\n",
          name, percentile(s, n, 50), percentile(s, n, 5), percentile(s, n, 95),
          s[n - 1]);
   free(s);
}

/* ---------------------------------------------------------------- resources */

struct Res {
   VkPhysicalDevice pd;
   VkDevice dev;
   VkDeviceSize buf_size;
   VkBuffer src_buf, dst_buf;
   VkDeviceMemory src_buf_mem, dst_buf_mem;
   /* colour images, one per role, so a family never needs a layout change */
   VkImage b2i_dst;   /* DST layout, written by b2i */
   VkImage i2b_src;   /* SRC layout, read by i2b */
   VkImage copy_src;  /* SRC layout, read by icopy and blit */
   VkImage copy_dst;  /* DST layout, written by icopy, blit and cclear */
   VkImage depth;     /* D32S8, DST layout, written by dclear */
   VkDeviceMemory b2i_dst_mem, i2b_src_mem, copy_src_mem, copy_dst_mem;
   VkDeviceMemory depth_mem;
   uint32_t regions;
   uint32_t region_size;
   uint32_t img_w, img_h, row_step;
   /* region arrays, built once */
   VkBufferCopy2 *copies;
   VkBufferImageCopy2 *bi_copies;
   VkImageCopy2 *img_copies;
   VkImageBlit2 *blits;
   VkImageSubresourceRange *cranges;
   VkImageSubresourceRange *dranges;
};

static uint32_t
find_memory_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   return UINT32_MAX;
}

static void
make_image(struct Res *r, VkFormat fmt, VkImageCreateFlags create,
           uint32_t layers, VkImageUsageFlags usage, VkImage *image,
           VkDeviceMemory *mem)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .flags = create,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = { r->img_w, r->img_h, 1 },
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(r->dev, &ici, NULL, image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(r->dev, *image, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory_type(
         r->pd, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   if (mai.memoryTypeIndex == UINT32_MAX) {
      fprintf(stderr, "FATAL no device-local memory type\n");
      exit(1);
   }
   CHECK(vkAllocateMemory(r->dev, &mai, NULL, mem));
   CHECK(vkBindImageMemory(r->dev, *image, *mem, 0));
}

static void
make_buffer(struct Res *r, VkBuffer *buf, VkDeviceMemory *mem)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = r->buf_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(r->dev, &bci, NULL, buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(r->dev, *buf, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      /* host-visible so nothing on this path waits for a device-local page
       * pool; the recorded commands are the same either way.
       */
      .memoryTypeIndex = find_memory_type(
         r->pd, req.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   if (mai.memoryTypeIndex == UINT32_MAX) {
      fprintf(stderr, "FATAL no host-visible memory type\n");
      exit(1);
   }
   CHECK(vkAllocateMemory(r->dev, &mai, NULL, mem));
   CHECK(vkBindBufferMemory(r->dev, *buf, *mem, 0));
}

/* ---------------------------------------------------------------- commands */

static void
rec_cb2(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdCopyBuffer2(cb, &(VkCopyBufferInfo2) {
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
      .srcBuffer = r->src_buf,
      .dstBuffer = r->dst_buf,
      .regionCount = r->regions,
      .pRegions = r->copies,
   });
}

static void
rec_b2i(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdCopyBufferToImage2(cb, &(VkCopyBufferToImageInfo2) {
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
      .srcBuffer = r->src_buf,
      .dstImage = r->b2i_dst,
      .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .regionCount = r->regions,
      .pRegions = r->bi_copies,
   });
}

static void
rec_i2b(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdCopyImageToBuffer2(cb, &(VkCopyImageToBufferInfo2) {
      .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
      .srcImage = r->i2b_src,
      .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .dstBuffer = r->dst_buf,
      .regionCount = r->regions,
      .pRegions = r->bi_copies,
   });
}

static void
rec_icopy(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdCopyImage2(cb, &(VkCopyImageInfo2) {
      .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2,
      .srcImage = r->copy_src,
      .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .dstImage = r->copy_dst,
      .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .regionCount = r->regions,
      .pRegions = r->img_copies,
   });
}

static void
rec_blit(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdBlitImage2(cb, &(VkBlitImageInfo2) {
      .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
      .srcImage = r->copy_src,
      .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .dstImage = r->copy_dst,
      .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .regionCount = r->regions,
      .pRegions = r->blits,
      .filter = VK_FILTER_NEAREST,
   });
}

static void
rec_cclear(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdClearColorImage(cb, r->copy_dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       &(VkClearColorValue){ .uint32 = { 0x11223344, 0, 0, 0 } },
                       r->regions, r->cranges);
}

static void
rec_dclear(VkCommandBuffer cb, void *arg)
{
   struct Res *r = arg;
   vkCmdClearDepthStencilImage(cb, r->depth,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               &(VkClearDepthStencilValue){ 1.0f, 0 }, r->regions,
                               r->dranges);
}

/* ------------------------------------------------------------------- main */

int
main(void)
{
   const uint32_t cycles = env_u32("RG_CYCLES", 400);
   const uint32_t cmds = env_u32("RG_CMDS", 4);
   const uint32_t regions = env_u32("RG_REGIONS", 16);
   const uint32_t region_size = env_u32("RG_SIZE", 4096);
   const uint32_t submit = env_u32("RG_SUBMIT", 1);

   struct Res r;
   memset(&r, 0, sizeof(r));
   r.regions = regions;
   r.region_size = region_size;
   r.img_w = env_u32("RG_IMG_W", 256);
   r.img_h = env_u32("RG_IMG_H", 256);
   r.row_step = MAX_(r.img_h / regions, 1u);

   static struct Family fam[FAM_COUNT] = {
      [FAM_CB2] = { "cb2_ns", rec_cb2 },
      [FAM_B2I] = { "b2i_ns", rec_b2i },
      [FAM_I2B] = { "i2b_ns", rec_i2b },
      [FAM_ICOPY] = { "icopy_ns", rec_icopy },
      [FAM_BLIT] = { "blit_ns", rec_blit },
      [FAM_CCLEAR] = { "cclear_ns", rec_cclear },
      [FAM_DCLEAR] = { "dclear_ns", rec_dclear },
   };
   for (int i = 0; i < FAM_COUNT; i++)
      fam[i].enabled = true;

   /* RG_ONLY isolates families: a single name means its gpu_ns is the price of
    * that command alone, since the submitted stream then holds nothing else.
    */
   const char *only = getenv("RG_ONLY");
   if (only && *only) {
      for (int i = 0; i < FAM_COUNT; i++)
         fam[i].enabled = false;
      char *dup = strdup(only);
      char *save = NULL;
      for (char *tok = strtok_r(dup, ", ", &save); tok;
           tok = strtok_r(NULL, ", ", &save)) {
         bool found = false;
         for (int i = 0; i < FAM_COUNT; i++) {
            /* accept "cb2" or the reported metric name "cb2_ns" */
            if (!strcasecmp(tok, fam[i].name) ||
                (strlen(tok) + 3 == strlen(fam[i].name) &&
                 !strncasecmp(tok, fam[i].name, strlen(tok)))) {
               fam[i].enabled = true;
               found = true;
            }
         }
         if (!found) {
            fprintf(stderr, "FATAL unknown family in RG_ONLY: %s\n", tok);
            return 1;
         }
      }
      free(dup);
   }

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-region-record-bench",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   }, NULL, &inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, NULL));
   if (!nd)
      return 1;
   VkPhysicalDevice devices[8];
   if (nd > 8)
      nd = 8;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, devices));
   VkPhysicalDevice pd = devices[0];

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("device: %s (vendor 0x%04x, chip_id 0x%08x)\n", props.deviceName,
          props.vendorID, props.deviceID);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties queues[16];
   if (nq > 16)
      nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }
   if (qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &(VkDeviceQueueCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = qf,
         .queueCount = 1,
         .pQueuePriorities = &prio,
      },
   }, NULL, &dev));
   r.dev = dev;
   r.pd = pd;

   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   /* Resources: two buffers and five images.  Each image has one fixed layout
    * for the whole run, which is what lets the same commands be recorded and
    * submitted hundreds of times without a barrier.
    */
   const VkDeviceSize stride = region_size + 64;
   r.buf_size = (VkDeviceSize) regions * stride * cmds + 4096;
   make_buffer(&r, &r.src_buf, &r.src_buf_mem);
   make_buffer(&r, &r.dst_buf, &r.dst_buf_mem);

   const VkImageUsageFlags xfer =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   make_image(&r, VK_FORMAT_R8_UNORM, 0, 1, xfer, &r.b2i_dst, &r.b2i_dst_mem);
   make_image(&r, VK_FORMAT_R8_UNORM, 0, 1, xfer, &r.i2b_src, &r.i2b_src_mem);
   make_image(&r, VK_FORMAT_R8_UNORM, 0, 1, xfer, &r.copy_src,
              &r.copy_src_mem);
   make_image(&r, VK_FORMAT_R8_UNORM, 0, regions, xfer, &r.copy_dst,
              &r.copy_dst_mem);
   make_image(&r, VK_FORMAT_D32_SFLOAT_S8_UINT, 0, regions,
              VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
              &r.depth, &r.depth_mem);

   /* One-time layout setup: everything that is read becomes TRANSFER_SRC and
    * everything that is written TRANSFER_DST.  UNDEFINED as the old layout
    * means no content is preserved, which is fine: bytes are the probes' job.
    */
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   }, NULL, &pool));
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &cb));

   struct Layouts {
      VkImage image;
      VkImageAspectFlags aspect;
      VkImageLayout layout;
      uint32_t layers;
   } layouts[] = {
      { r.i2b_src, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1 },
      { r.copy_src, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 1 },
      { r.b2i_dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1 },
      { r.copy_dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        regions },
      { r.depth, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, regions },
   };
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   {
      VkImageMemoryBarrier b[5];
      for (unsigned i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++) {
         b[i] = (VkImageMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT |
                             VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = layouts[i].layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = layouts[i].image,
            .subresourceRange = {
               .aspectMask = layouts[i].aspect,
               .levelCount = 1,
               .layerCount = layouts[i].layers,
            },
         };
      }
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           (uint32_t) (sizeof(layouts) / sizeof(layouts[0])), b);
   }
   CHECK(vkEndCommandBuffer(cb));
   CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo) {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   /* Region arrays.  The shapes are the ones the correctness probes use, so the
    * driver takes the same per-region loop: rows of one image for the
    * buffer<->image and image paths, disjoint blocks for the buffer path, one
    * subresource range per layer for the clears.
    */
   r.copies = calloc(regions, sizeof(*r.copies));
   r.bi_copies = calloc(regions, sizeof(*r.bi_copies));
   r.img_copies = calloc(regions, sizeof(*r.img_copies));
   r.blits = calloc(regions, sizeof(*r.blits));
   r.cranges = calloc(regions, sizeof(*r.cranges));
   r.dranges = calloc(regions, sizeof(*r.dranges));
   if (!r.copies || !r.bi_copies || !r.img_copies || !r.blits || !r.cranges ||
       !r.dranges)
      return 1;

   for (uint32_t i = 0; i < regions; i++) {
      const VkDeviceSize off = (VkDeviceSize) i * stride;
      r.copies[i] = (VkBufferCopy2){
         .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
         .srcOffset = off,
         .dstOffset = off,
         .size = region_size,
      };
      r.bi_copies[i] = (VkBufferImageCopy2){
         .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
         .bufferOffset = off,
         .bufferRowLength = r.img_w,
         .bufferImageHeight = 1,
         .imageSubresource = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .layerCount = 1,
         },
         .imageOffset = { .y = (int32_t) (i * r.row_step) },
         .imageExtent = { r.img_w, 1, 1 },
      };
      r.img_copies[i] = (VkImageCopy2){
         .sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2,
         .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .srcOffset = { .y = (int32_t) (i * r.row_step) },
         .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .dstOffset = { .y = (int32_t) (i * r.row_step) },
         .extent = { r.img_w, 1, 1 },
      };
      r.blits[i] = (VkImageBlit2){
         .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
         .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .srcOffsets = {
            { 0, (int32_t) (i * r.row_step), 0 },
            { (int32_t) r.img_w, (int32_t) (i * r.row_step + 1), 1 },
         },
         .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .dstOffsets = {
            { 0, (int32_t) (i * r.row_step), 0 },
            { (int32_t) r.img_w, (int32_t) (i * r.row_step + 1), 1 },
         },
      };
      r.cranges[i] = (VkImageSubresourceRange){
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .levelCount = 1,
         .baseArrayLayer = i,
         .layerCount = 1,
      };
      r.dranges[i] = (VkImageSubresourceRange){
         .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
         .levelCount = 1,
         .baseArrayLayer = i,
         .layerCount = 1,
      };
   }

   for (int i = 0; i < FAM_COUNT; i++) {
      fam[i].arg = &r;
      fam[i].acc = calloc(cycles, sizeof(*fam[i].acc));
      if (!fam[i].acc)
         return 1;
   }

   uint64_t *rec = calloc(cycles, sizeof(*rec));
   uint64_t *cpu = calloc(cycles, sizeof(*cpu));
   uint64_t *sync_ = calloc(cycles, sizeof(*sync_));
   uint64_t *gpu = calloc(cycles, sizeof(*gpu));
   if (!rec || !cpu || !sync_ || !gpu)
      return 1;

   VkQueryPool query = VK_NULL_HANDLE;
   if (submit) {
      CHECK(vkCreateQueryPool(dev, &(VkQueryPoolCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TIMESTAMP,
         .queryCount = 2,
      }, NULL, &query));
   }

   printf("shape: cycles=%u cmds=%u regions=%u size=%u img=%ux%u row_step=%u "
          "submit=%u only=%s\n",
          cycles, cmds, regions, region_size, r.img_w, r.img_h, r.row_step,
          submit, only && *only ? only : "all");

   for (uint32_t i = 0; i < cycles; i++) {
      if (query)
         vkResetQueryPool(dev, query, 0, 2);

      CHECK(vkResetCommandBuffer(cb, 0));

      /* The timed window is reset -> begin -> all commands -> end.  Nothing of
       * the submit is inside it: in a game the queue is not drained after every
       * frame, so submit and wait time would be an artefact of this shape, and
       * the patches under test change only what recording does.
       */
      uint64_t t0 = now_ns();
      CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      }));
      if (query)
         vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, query, 0);

      for (uint32_t c = 0; c < cmds; c++) {
         for (int f = 0; f < FAM_COUNT; f++) {
            if (!fam[f].enabled)
               continue;
            uint64_t f0 = now_ns();
            fam[f].record(cb, fam[f].arg);
            fam[f].acc[i] += now_ns() - f0;
         }
      }

      if (query)
         vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, query, 1);
      CHECK(vkEndCommandBuffer(cb));
      uint64_t t_rec = now_ns();

      if (submit) {
         CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo) {
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &cb,
         }, VK_NULL_HANDLE));
         CHECK(vkQueueWaitIdle(queue));
      }
      uint64_t t1 = now_ns();

      uint64_t ts[2] = { 0, 0 };
      if (query) {
         CHECK(vkGetQueryPoolResults(dev, query, 0, 2, sizeof(ts), ts,
                                     sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT |
                                        VK_QUERY_RESULT_WAIT_BIT));
         gpu[i] = ts[1] > ts[0] ? ts[1] - ts[0] : 0;
      }

      rec[i] = t_rec - t0;
      sync_[i] = t1 - t_rec;
      cpu[i] = t1 - t0;
   }

   printf("\n");
   report("record_ns", rec, cycles);
   if (submit) {
      report("gpu_ns", gpu, cycles);
      report("sync_ns", sync_, cycles);
      report("cpu_ns", cpu, cycles);
   }
   for (int f = 0; f < FAM_COUNT; f++) {
      if (!fam[f].enabled)
         continue;
      /* per-command ns for this family: the cycle accumulator holds `cmds` of
       * them, and dividing before the median keeps the metric comparable with
       * the packet counts of the patch headers.
       */
      uint64_t *per = malloc(cycles * sizeof(*per));
      for (uint32_t i = 0; i < cycles; i++)
         per[i] = fam[f].acc[i] / cmds;
      report(fam[f].name, per, cycles);
      free(per);
   }

   printf("\nRESULT: %u cycles, %u commands per family per cycle, %u regions "
          "per command\n",
          cycles, cmds, regions);

   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return 0;
}
