/*
 * Deterministic Vulkan microbenchmark for 0018 on A740 / a7xx gen2.
 *
 * It copies between two non-mutable, tiled, UBWC RGBA8 images whose formats
 * differ only in numerical interpretation (UNORM vs UINT).  On gen2 both
 * formats map to the same fd6_ubwc_compat_mode(), so 0018 takes a direct
 * reinterpretation blit while the pre-0018 driver stages through a linear
 * scratch BO and emits a flush/WFI between the two blits.
 *
 * Four images are used so that each submit contains two independent copies
 * with no overlapping src/dst subresources and no artificial barriers:
 *
 *   img[0] UNORM -> img[1] UINT
 *   img[2] UINT  -> img[3] UNORM
 *
 * A one-time correctness pass copies a deterministic byte pattern into the
 * two source images, performs the same two copies, reads both destinations
 * back and checks every byte before any timing starts.
 *
 * Output is raw per-iteration GPU/CPU ns plus median/p5/p95, in the format
 * consumed by scripts/summarize-bench.py.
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
#define WARMUP 20u
#define ITERS 200u

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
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
percentile(uint64_t *sorted, uint32_t n, uint32_t pct)
{
   if (!n)
      return 0;
   uint64_t idx = (uint64_t) (n - 1) * pct / 100u;
   return sorted[idx];
}

static uint32_t
find_mem_type(VkPhysicalDeviceMemoryProperties *mp,
              VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   return UINT32_MAX;
}

static void
fill_pattern(uint8_t *p, size_t n)
{
   for (size_t i = 0; i < n; i++)
      p[i] = (uint8_t) ((i * 0x1000193u) ^ 0x5a17a17u);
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
           VkImageLayout old_layout, VkImageLayout new_layout,
           VkAccessFlags src_access, VkAccessFlags dst_access)
{
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcAccessMask = src_access,
      .dstAccessMask = dst_access,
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

static VkBufferImageCopy
buffer_image_copy(VkDeviceSize offset)
{
   VkBufferImageCopy copy = {
      .bufferOffset = offset,
      .bufferRowLength = 0,
      .bufferImageHeight = 0,
      .imageSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .imageOffset = { 0, 0, 0 },
      .imageExtent = { W, H, 1 },
   };
   return copy;
}

static VkImageCopy
image_copy(void)
{
   VkImageCopy copy = {
      .srcSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .srcOffset = { 0, 0, 0 },
      .dstSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .dstOffset = { 0, 0, 0 },
      .extent = { W, H, 1 },
   };
   return copy;
}

int
main(void)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-0018-copy-bench",
      .applicationVersion = 1,
      .pEngineName = "none",
      .engineVersion = 1,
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

   uint32_t qf = UINT32_MAX;
   uint32_t qf_count = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
   VkQueueFamilyProperties *qfs = calloc(qf_count, sizeof(*qfs));
   if (!qfs)
      return 1;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
   for (uint32_t i = 0; i < qf_count; i++) {
      if (qfs[i].queueFlags & VK_QUEUE_TRANSFER_BIT) {
         qf = i;
         break;
      }
   }
   free(qfs);
   if (qf == UINT32_MAX) {
      fprintf(stderr, "FATAL no transfer queue\n");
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

   uint32_t device_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   uint32_t host_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (device_mem == UINT32_MAX || host_mem == UINT32_MAX) {
      fprintf(stderr, "FATAL no suitable memory types\n");
      return 1;
   }

   struct Image img[4];
   create_image(dev, VK_FORMAT_R8G8B8A8_UNORM, device_mem, &img[0]);
   create_image(dev, VK_FORMAT_R8G8B8A8_UINT, device_mem, &img[1]);
   create_image(dev, VK_FORMAT_R8G8B8A8_UINT, device_mem, &img[2]);
   create_image(dev, VK_FORMAT_R8G8B8A8_UNORM, device_mem, &img[3]);

   struct Buffer srcbuf, readback;
   create_buffer(dev, IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 host_mem, true, &srcbuf);
   create_buffer(dev, 2 * IMAGE_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                 host_mem, true, &readback);
   fill_pattern(srcbuf.map, IMAGE_BYTES);

   bool timestamps = props.limits.timestampPeriod > 0.0f;
   VkQueryPool query = VK_NULL_HANDLE;
   if (timestamps) {
      VkQueryPoolCreateInfo qpci = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TIMESTAMP,
         .queryCount = 2,
      };
      CHECK(vkCreateQueryPool(dev, &qpci, NULL, &query));
   }

   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &cpci, NULL, &pool));

   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer init_cb, timed_cb;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &init_cb));
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &timed_cb));

   /* One-time correctness pass: fill both source images, do the two copies,
    * read both destinations back, then leave the images in the layouts used
    * by the timed command buffer.
    */
   CHECK(vkBeginCommandBuffer(init_cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   transition(init_cb, img[0].image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT);
   transition(init_cb, img[2].image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT);
   transition(init_cb, img[1].image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT);
   transition(init_cb, img[3].image, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
              VK_ACCESS_TRANSFER_WRITE_BIT);

   VkBufferImageCopy b2i = buffer_image_copy(0);
   vkCmdCopyBufferToImage(init_cb, srcbuf.buffer, img[0].image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b2i);
   vkCmdCopyBufferToImage(init_cb, srcbuf.buffer, img[2].image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b2i);

   transition(init_cb, img[0].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   transition(init_cb, img[2].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);

   VkImageCopy c = image_copy();
   vkCmdCopyImage(init_cb, img[0].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  img[1].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
   vkCmdCopyImage(init_cb, img[2].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  img[3].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);

   transition(init_cb, img[1].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
   transition(init_cb, img[3].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);

   VkBufferImageCopy i2b0 = buffer_image_copy(0);
   VkBufferImageCopy i2b1 = buffer_image_copy(IMAGE_BYTES);
   vkCmdCopyImageToBuffer(init_cb, img[1].image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buffer, 1, &i2b0);
   vkCmdCopyImageToBuffer(init_cb, img[3].image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback.buffer, 1, &i2b1);

   transition(init_cb, img[1].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
   transition(init_cb, img[3].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
   CHECK(vkEndCommandBuffer(init_cb));

   CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo) {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &init_cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   if (memcmp(readback.map, srcbuf.map, IMAGE_BYTES) ||
       memcmp((char *) readback.map + IMAGE_BYTES, srcbuf.map, IMAGE_BYTES)) {
      fprintf(stderr, "FATAL byte-exact copy verification failed\n");
      return 1;
   }

   CHECK(vkBeginCommandBuffer(timed_cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   if (timestamps)
      vkCmdWriteTimestamp(timed_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          query, 0);
   vkCmdCopyImage(timed_cb, img[0].image,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img[1].image,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
   vkCmdCopyImage(timed_cb, img[2].image,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img[3].image,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
   if (timestamps)
      vkCmdWriteTimestamp(timed_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          query, 1);
   CHECK(vkEndCommandBuffer(timed_cb));

   uint64_t *cpu = calloc(ITERS, sizeof(*cpu));
   uint64_t *gpu = calloc(ITERS, sizeof(*gpu));
   if (!cpu || !gpu)
      return 1;

   uint32_t recorded = 0;
   for (uint32_t i = 0; i < WARMUP + ITERS; i++) {
      if (timestamps)
         vkResetQueryPool(dev, query, 0, 2);
      uint64_t t0 = now_ns();
      CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo) {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &timed_cb,
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
      uint64_t t1 = now_ns();

      if (i >= WARMUP) {
         cpu[recorded] = t1 - t0;
         if (timestamps) {
            uint64_t ts[2];
            CHECK(vkGetQueryPoolResults(dev, query, 0, 2, sizeof(ts), ts,
                                        sizeof(uint64_t),
                                        VK_QUERY_RESULT_64_BIT |
                                           VK_QUERY_RESULT_WAIT_BIT));
            if (ts[1] >= ts[0])
               gpu[recorded] = (uint64_t) ((double) (ts[1] - ts[0]) *
                                           props.limits.timestampPeriod);
         }
         recorded++;
      }
   }

   qsort(cpu, recorded, sizeof(*cpu), cmp_u64);
   qsort(gpu, recorded, sizeof(*gpu), cmp_u64);

   printf("device=%s workload=0018-copy iters=%u warmup=%u timestamps=%d\n",
          props.deviceName, ITERS, WARMUP, timestamps ? 1 : 0);
   printf("verify=byte-exact mem_unorm=%" PRIu64 " mem_uint=%" PRIu64
          " linear=%u\n",
          (uint64_t) img[0].mem_size, (uint64_t) img[1].mem_size,
          IMAGE_BYTES);
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu, recorded, 50), percentile(cpu, recorded, 5),
          percentile(cpu, recorded, 95));
   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu, recorded, 50), percentile(gpu, recorded, 5),
          percentile(gpu, recorded, 95));
   for (uint32_t i = 0; i < recorded; i++)
      printf("iter=%u gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 "\n", i, gpu[i],
             cpu[i]);
   return 0;
}
