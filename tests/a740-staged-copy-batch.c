/*
 * Deterministic A740 probe/benchmark for multi-region staged vkCmdCopyImage2.
 *
 * Source is tiled UBWC R8G8B8A8_UNORM and destination is tiled UBWC R32_UINT.
 * Those formats have different UBWC compatibility classes on A740/gen2, so the
 * copy takes the staging-blit path in tu_copy_image_to_image() without a
 * component swap.  The copy command contains GRID*GRID independent
 * non-overlapping regions, so the current driver pays one scratch staging pass,
 * one flush/WFI chain, and one destination pass per region.
 *
 * A one-time byte-exact correctness pass checks both copied regions and
 * untouched regions before timing.  Timed values are GPU timestamp ns and CPU
 * submit+wait ns with warmup and median/p5/p95.  No FPS claim is made.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define W 512u
#define H 512u
#define BPP 4u
#define IMAGE_BYTES (W * H * BPP)

static uint32_t
env_u32(const char *name, uint32_t fallback)
{
   const char *value = getenv(name);
   if (!value || !*value)
      return fallback;
   char *end = NULL;
   unsigned long parsed = strtoul(value, &end, 10);
   if (end == value || *end || parsed == 0 || parsed > 100000)
      return fallback;
   return (uint32_t) parsed;
}

#define WARMUP env_u32("WARMUP", 20u)
#define ITERS env_u32("ITERS", 200u)

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                     \
      if (r_ != VK_SUCCESS) {                                                \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,       \
                 #x, (int) r_);                                              \
         exit(1);                                                            \
      }                                                                     \
   } while (0)

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
   return (x > y) - (x < y);
}

static uint64_t
percentile(uint64_t *values, uint32_t n, uint32_t pct)
{
   uint64_t *copy = malloc(sizeof(*copy) * n);
   memcpy(copy, values, sizeof(*copy) * n);
   qsort(copy, n, sizeof(*copy), cmp_u64);
   uint64_t idx = (uint64_t) (n - 1) * pct / 100u;
   uint64_t result = copy[idx];
   free(copy);
   return result;
}

static uint32_t
find_mem_type(VkPhysicalDeviceMemoryProperties *mp,
              VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "FATAL no memory type for flags 0x%x\n", (unsigned) want);
   exit(1);
}

static void
fill_pattern(uint8_t *p, size_t n, uint32_t seed)
{
   for (size_t i = 0; i < n; i++)
      p[i] = (uint8_t) ((i * 0x1000193u) ^ seed);
}

struct Image {
   VkImage image;
   VkDeviceMemory memory;
   VkDeviceSize mem_size;
};

static void
create_image(VkDevice dev, VkFormat format, uint32_t device_mem,
             struct Image *out)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(dev, &ici, NULL, &out->image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, out->image, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = device_mem,
   };
   CHECK(vkAllocateMemory(dev, &mai, NULL, &out->memory));
   CHECK(vkBindImageMemory(dev, out->image, out->memory, 0));
   out->mem_size = req.size;
}

struct Buffer {
   VkBuffer buffer;
   VkDeviceMemory memory;
   void *map;
};

static void
create_buffer(VkDevice dev, VkDeviceSize size, VkBufferUsageFlags usage,
              uint32_t memory_type, bool map_it, struct Buffer *out)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(dev, &bci, NULL, &out->buffer));

   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, out->buffer, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = memory_type,
   };
   CHECK(vkAllocateMemory(dev, &mai, NULL, &out->memory));
   CHECK(vkBindBufferMemory(dev, out->buffer, out->memory, 0));
   out->map = NULL;
   if (map_it)
      CHECK(vkMapMemory(dev, out->memory, 0, size, 0, &out->map));
}

static void
transition(VkCommandBuffer cb, VkImage image,
           VkImageLayout old_layout, VkImageLayout new_layout)
{
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT |
                       VK_ACCESS_TRANSFER_WRITE_BIT,
      .image = image,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);
}

int
main(void)
{
   const char *grid_env = getenv("GRID");
   unsigned grid = grid_env ? (unsigned) atoi(grid_env) : 8u;
   if (grid < 1 || grid > 16 || W % grid || H % grid) {
      fprintf(stderr, "FATAL GRID must divide %ux%u (1..16)\n", W, H);
      return 1;
   }
   const uint32_t region_count = grid * grid;
   const uint32_t region_w = W / grid;
   const uint32_t region_h = H / grid;

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-staged-copy-batch",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   VkInstance instance;
   CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t pd_count = 1;
   VkPhysicalDevice pd;
   CHECK(vkEnumeratePhysicalDevices(instance, &pd_count, &pd));
   if (!pd_count) {
      fprintf(stderr, "FATAL no Vulkan device\n");
      return 1;
   }

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t device_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   uint32_t host_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

   uint32_t qf_count = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
   VkQueueFamilyProperties *qfs = malloc(sizeof(*qfs) * qf_count);
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < qf_count; i++) {
      if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }
   free(qfs);
   if (qf == UINT32_MAX) {
      fprintf(stderr, "FATAL no graphics queue\n");
      return 1;
   }

   float priority = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qf,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkCommandPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pool_info, NULL, &pool));

   struct Image src, dst;
   create_image(dev, VK_FORMAT_R8G8B8A8_UNORM, device_mem, &src);
   create_image(dev, VK_FORMAT_R32_UINT, device_mem, &dst);
   printf("device: %s\n", props.deviceName);
   printf("regions: %u (%ux%u tiles), src_memreq=%" PRIu64
          " dst_memreq=%" PRIu64 "\n", region_count, region_w, region_h,
          (uint64_t) src.mem_size, (uint64_t) dst.mem_size);

   struct Buffer src_fill, dst_fill, src_read, dst_read;
   create_buffer(dev, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 host_mem, true, &src_fill);
   create_buffer(dev, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 host_mem, true, &dst_fill);
   create_buffer(dev, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                 host_mem, true, &src_read);
   create_buffer(dev, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                 host_mem, true, &dst_read);
   fill_pattern(src_fill.map, IMAGE_BYTES, 0x5a17a17u);
   fill_pattern(dst_fill.map, IMAGE_BYTES, 0x1234567u);

   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 3 + WARMUP + ITERS,
   };
   VkCommandBuffer *cbs = malloc(sizeof(*cbs) * (3 + WARMUP + ITERS));
   CHECK(vkAllocateCommandBuffers(dev, &cbai, cbs));

   VkQueryPoolCreateInfo qpi = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2 * ITERS,
   };
   VkQueryPool query_pool;
   CHECK(vkCreateQueryPool(dev, &qpi, NULL, &query_pool));

   VkImageCopy2 *regions = calloc(region_count, sizeof(*regions));
   for (uint32_t gy = 0; gy < grid; gy++) {
      for (uint32_t gx = 0; gx < grid; gx++) {
         uint32_t i = gy * grid + gx;
         regions[i] = (VkImageCopy2) {
            .sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2,
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .srcOffset = { gx * region_w, gy * region_h, 0 },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstOffset = { gx * region_w, gy * region_h, 0 },
            .extent = { region_w, region_h, 1 },
         };
      }
   }
   VkCopyImageInfo2 copy_info = {
      .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2,
      .srcImage = src.image,
      .dstImage = dst.image,
      .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .regionCount = region_count,
      .pRegions = regions,
   };

   VkBufferImageCopy full_copy = {
      .bufferRowLength = 0,
      .bufferImageHeight = 0,
      .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
      .imageOffset = { 0, 0, 0 },
      .imageExtent = { W, H, 1 },
   };

   VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cbs[0],
   };

   /* Setup: load both images, move src to TRANSFER_SRC, dst stays TRANSFER_DST. */
   CHECK(vkBeginCommandBuffer(cbs[0], &begin));
   transition(cbs[0], src.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   transition(cbs[0], dst.image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdCopyBufferToImage(cbs[0], src_fill.buffer, src.image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &full_copy);
   vkCmdCopyBufferToImage(cbs[0], dst_fill.buffer, dst.image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &full_copy);
   transition(cbs[0], src.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   CHECK(vkEndCommandBuffer(cbs[0]));
   CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   /* Correctness copy plus readback in a separate command buffer. */
   CHECK(vkBeginCommandBuffer(cbs[1], &begin));
   vkCmdCopyImage2(cbs[1], &copy_info);
   transition(cbs[1], src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   transition(cbs[1], dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vkCmdCopyImageToBuffer(cbs[1], src.image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          src_read.buffer, 1, &full_copy);
   vkCmdCopyImageToBuffer(cbs[1], dst.image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst_read.buffer, 1, &full_copy);
   CHECK(vkEndCommandBuffer(cbs[1]));
   submit.pCommandBuffers = &cbs[1];
   CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   uint64_t mismatches = 0;
   const uint8_t *s = src_read.map;
   const uint8_t *d = dst_read.map;
   for (uint32_t y = 0; y < H; y++) {
      for (uint32_t x = 0; x < W; x++) {
         uint32_t gx = x / region_w, gy = y / region_h;
         bool copied = (gx < grid && gy < grid &&
                        x >= gx * region_w && x < (gx + 1) * region_w &&
                        y >= gy * region_h && y < (gy + 1) * region_h);
         for (uint32_t c = 0; c < BPP; c++) {
            uint32_t byte = (y * W + x) * BPP + c;
            uint8_t expected = copied ? s[byte] :
               (uint8_t) ((byte * 0x1000193u) ^ 0x1234567u);
            if (d[byte] != expected)
               mismatches++;
         }
      }
   }
   printf("correctness: %s (mismatches=%" PRIu64 ")\n",
          mismatches ? "FAIL" : "PASS", mismatches);
   if (mismatches)
      return 1;

   /* Restore dst layout for the timed copies. */
   CHECK(vkBeginCommandBuffer(cbs[2], &begin));
   transition(cbs[2], dst.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   CHECK(vkEndCommandBuffer(cbs[2]));
   submit.pCommandBuffers = &cbs[2];
   CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   for (uint32_t i = 0; i < WARMUP; i++) {
      VkCommandBuffer cb = cbs[3 + i];
      CHECK(vkBeginCommandBuffer(cb, &begin));
      vkCmdCopyImage2(cb, &copy_info);
      CHECK(vkEndCommandBuffer(cb));
   }
   for (uint32_t i = 0; i < ITERS; i++) {
      VkCommandBuffer cb = cbs[3 + WARMUP + i];
      CHECK(vkBeginCommandBuffer(cb, &begin));
      vkCmdResetQueryPool(cb, query_pool, 2 * i, 2);
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          query_pool, 2 * i);
      vkCmdCopyImage2(cb, &copy_info);
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                          query_pool, 2 * i + 1);
      CHECK(vkEndCommandBuffer(cb));
   }

   for (uint32_t i = 0; i < WARMUP; i++) {
      submit.pCommandBuffers = &cbs[3 + i];
      CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
   }

   uint64_t *cpu_ns = malloc(sizeof(*cpu_ns) * ITERS);
   uint64_t *gpu_ns = malloc(sizeof(*gpu_ns) * ITERS);
   for (uint32_t i = 0; i < ITERS; i++) {
      submit.pCommandBuffers = &cbs[3 + WARMUP + i];
      uint64_t start = now_ns();
      CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
      cpu_ns[i] = now_ns() - start;

      uint64_t stamps[2];
      CHECK(vkGetQueryPoolResults(dev, query_pool, 2 * i, 2,
                                  sizeof(stamps), stamps,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT |
                                     VK_QUERY_RESULT_WAIT_BIT));
      uint64_t delta = stamps[1] > stamps[0] ? stamps[1] - stamps[0] : 0;
      gpu_ns[i] = (uint64_t) ((double) delta * props.limits.timestampPeriod);
   }

   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu_ns, ITERS, 50), percentile(gpu_ns, ITERS, 5),
          percentile(gpu_ns, ITERS, 95));
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu_ns, ITERS, 50), percentile(cpu_ns, ITERS, 5),
          percentile(cpu_ns, ITERS, 95));

   free(gpu_ns);
   free(cpu_ns);
   free(regions);
   free(cbs);
   vkDestroyQueryPool(dev, query_pool, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyBuffer(dev, src_fill.buffer, NULL);
   vkFreeMemory(dev, src_fill.memory, NULL);
   vkDestroyBuffer(dev, dst_fill.buffer, NULL);
   vkFreeMemory(dev, dst_fill.memory, NULL);
   vkDestroyBuffer(dev, src_read.buffer, NULL);
   vkFreeMemory(dev, src_read.memory, NULL);
   vkDestroyBuffer(dev, dst_read.buffer, NULL);
   vkFreeMemory(dev, dst_read.memory, NULL);
   vkDestroyImage(dev, src.image, NULL);
   vkFreeMemory(dev, src.memory, NULL);
   vkDestroyImage(dev, dst.image, NULL);
   vkFreeMemory(dev, dst.memory, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(instance, NULL);
   return 0;
}
