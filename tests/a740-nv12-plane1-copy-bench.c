/*
 * Deterministic A/B bench for the NV12 plane-1 copy decision on A740.
 *
 * tests/a740-nv12-plane1-copy-probe.c established, with TU_DEBUG=perf counts, that four
 * of its copies go through a linear staging BO on out/stock27 and take a direct
 * reinterpretation blit on the shipped line: the pair is NV12 plane 1 (whose plane
 * format is R8G8 and whose UBWC compat type is the 16 bpp class) against an R16_UNORM
 * image, reported by the driver as
 *
 *   staging between UBWC formats r8g8_unorm -> r16_unorm (src ubwc=1 tile=3,
 *   dst ubwc=1 tile=3, 32x32x1, 1 layers)
 *
 * on the pre-0018 arm and silent on the post-0018 arm, byte-exact on both.  That probe
 * counts the path change; this bench prices it.
 *
 * Two workloads, so the delta has a control inside the same instrument:
 *
 *   NCB_SHAPE=r16    NV12 plane 1 <-> R16_UNORM.  Different formats, same size class
 *                    and same UBWC compat type: the pair that flipped.
 *   NCB_SHAPE=r8g8   NV12 plane 1 <-> R8G8_UNORM.  The plane's own format on both
 *                    sides, so tu_copy_image_format_info_init() answers it in its first
 *                    branch ("images that share a format can always be copied
 *                    directly") on either arm.  This is the inert arm: any delta here
 *                    is the instrument, not the decision.
 *
 * Each submit holds two independent copies in opposite directions, with no overlapping
 * subresources and no barrier between them, so a staging path costs its scratch BO
 * traffic and its flush/WFI pair twice rather than hiding behind one:
 *
 *   nv[0] plane 1 -> single[0]        single[1] -> nv[1] plane 1
 *
 * A one-time correctness pass runs before any timing: a deterministic pattern into both
 * sources, the two copies, both destinations read back and compared byte by byte.  A
 * run that fails verification prints VERIFY=FAIL and exits 1, because timing a path that
 * does not move the right bytes is not a price.
 *
 * Output is the format scripts/run-ab-bench.sh and scripts/summarize-bench.py consume:
 * gpu_ns and cpu_ns median/p5/p95 plus per-iteration lines.
 *
 *   NCB_SHAPE=r16|r8g8             workload (default r16)
 *   NCB_W=<texels>                 NV12 width and height (default 512; plane 1 is half)
 *   NCB_ITERS / NCB_WARMUP         timing loop (default 200 / 20)
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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
   return sorted[(uint64_t) (n - 1) * pct / 100u];
}

static uint8_t
pattern_byte(uint64_t i)
{
   return (uint8_t) ((i * 37u + 11u) ^ (i >> 3));
}

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static uint32_t qfamily;
static VkPhysicalDeviceProperties props;
static uint32_t dev_mem_type, host_mem_type;

static uint32_t
find_mem_type(VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(phys, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "FATAL no memory type for 0x%x\n", want);
   exit(1);
}

struct Img {
   VkImage img;
   VkDeviceMemory mem;
   VkDeviceSize size;
};

static void
create_image(struct Img *out, VkFormat fmt, uint32_t w, uint32_t h)
{
   memset(out, 0, sizeof(*out));
   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = fmt,
                          .extent = { w, h, 1 },
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                       NULL, &out->img));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, out->img, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = dev_mem_type },
                          NULL, &out->mem));
   CHECK(vkBindImageMemory(device, out->img, out->mem, 0));
   out->size = req.size;
}

struct Buf {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
};

static void
create_buf(struct Buf *out, VkDeviceSize size, bool host_ptr)
{
   memset(out, 0, sizeof(*out));
   CHECK(vkCreateBuffer(device,
                        &(VkBufferCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                           .size = size,
                           .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                    VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                        NULL, &out->buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(device, out->buf, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = host_mem_type },
                          NULL, &out->mem));
   CHECK(vkBindBufferMemory(device, out->buf, out->mem, 0));
   if (host_ptr)
      CHECK(vkMapMemory(device, out->mem, 0, size, 0, &out->map));
}

/* The barrier carries a VkMemoryBarrier on purpose: with zero barrier structs
 * vkCmdPipelineBarrier is an execution dependency only, so a read after it would not
 * see the write before it.  A bench that verifies with such a barrier cannot tell a
 * wrong driver from a missing availability operation.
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

static void
to_general(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect)
{
   const VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = 0,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_GENERAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = {
         .aspectMask = aspect,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

int
main(void)
{
   const char *shape = getenv("NCB_SHAPE");
   const bool r16 = !shape || strcmp(shape, "r16") == 0;
   const uint32_t W = (uint32_t) (getenv("NCB_W") ? atoi(getenv("NCB_W")) : 512);
   const uint32_t P = W / 2; /* plane 1 is half in each direction */
   const VkDeviceSize plane_bytes = (VkDeviceSize) P * P * 2;
   const uint32_t iters =
      (uint32_t) (getenv("NCB_ITERS") ? atoi(getenv("NCB_ITERS")) : 200);
   const uint32_t warmup =
      (uint32_t) (getenv("NCB_WARMUP") ? atoi(getenv("NCB_WARMUP")) : 20);

   const VkFormat NV12 = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   const VkFormat single_fmt = r16 ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8G8_UNORM;

   const VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-nv12-plane1-copy-bench",
      /* 1.3, not 1.1: the timestamp reset below calls vkResetQueryPool, which is core
       * in 1.2, and an instance asking for less resolves that entry point to NULL - a
       * segfault rather than a clean error.  The shapes this bench creates are core in
       * 1.1; the version is asked for the entry point.
       */
      .apiVersion = VK_API_VERSION_1_3,
   };
   CHECK(vkCreateInstance(
      &(VkInstanceCreateInfo){
         .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
         .pApplicationInfo = &app },
      NULL, &instance));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   VkPhysicalDevice devs[8];
   if (n > 8)
      n = 8;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, devs));
   phys = devs[0];
   for (uint32_t i = 0; i < n; i++) {
      vkGetPhysicalDeviceProperties(devs[i], &props);
      if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
         phys = devs[i];
         break;
      }
   }
   vkGetPhysicalDeviceProperties(phys, &props);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties qp[16];
   if (qn > 16)
      qn = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qp);
   for (uint32_t i = 0; i < qn; i++) {
      if (qp[i].queueFlags & VK_QUEUE_TRANSFER_BIT) {
         qfamily = i;
         break;
      }
   }
   const float prio = 1.0f;
   CHECK(vkCreateDevice(phys,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .queueCreateInfoCount = 1,
                           .pQueueCreateInfos =
                              &(VkDeviceQueueCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                 .queueFamilyIndex = qfamily,
                                 .queueCount = 1,
                                 .pQueuePriorities = &prio } },
                        NULL, &device));
   vkGetDeviceQueue(device, qfamily, 0, &queue);

   dev_mem_type =
      find_mem_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   host_mem_type = find_mem_type(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

   struct Img nv[2], single[2];
   create_image(&nv[0], NV12, W, W);
   create_image(&nv[1], NV12, W, W);
   create_image(&single[0], single_fmt, P, P);
   create_image(&single[1], single_fmt, P, P);

   struct Buf fill, readback;
   create_buf(&fill, plane_bytes, true);
   create_buf(&readback, plane_bytes, true);
   uint8_t *pattern = fill.map;
   for (VkDeviceSize i = 0; i < plane_bytes; i++)
      pattern[i] = pattern_byte(i);
   memset(readback.map, 0, plane_bytes);

   const VkImageAspectFlags PLANE1 = VK_IMAGE_ASPECT_PLANE_1_BIT;

   /* Correctness pass: fill both sources, do the two timed copies once, read both
    * destinations back, compare every byte.
    */
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = qfamily },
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

   to_general(cb, nv[0].img, PLANE1);
   to_general(cb, nv[1].img, PLANE1);
   to_general(cb, single[0].img, VK_IMAGE_ASPECT_COLOR_BIT);
   to_general(cb, single[1].img, VK_IMAGE_ASPECT_COLOR_BIT);
   barrier_transfer(cb);

   /* nv[0] plane 1 and single[1] are the two sources */
   vkCmdCopyBufferToImage(cb, fill.buf, nv[0].img, VK_IMAGE_LAYOUT_GENERAL, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = P,
                             .bufferImageHeight = P,
                             .imageSubresource = { PLANE1, 0, 0, 1 },
                             .imageExtent = { P, P, 1 } });
   vkCmdCopyBufferToImage(cb, fill.buf, single[1].img, VK_IMAGE_LAYOUT_GENERAL, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = P,
                             .bufferImageHeight = P,
                             .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                             .imageExtent = { P, P, 1 } });
   barrier_transfer(cb);

   vkCmdCopyImage(cb, nv[0].img, VK_IMAGE_LAYOUT_GENERAL, single[0].img,
                  VK_IMAGE_LAYOUT_GENERAL, 1,
                  &(VkImageCopy){
                     .srcSubresource = { PLANE1, 0, 0, 1 },
                     .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                     .extent = { P, P, 1 } });
   vkCmdCopyImage(cb, single[1].img, VK_IMAGE_LAYOUT_GENERAL, nv[1].img,
                  VK_IMAGE_LAYOUT_GENERAL, 1,
                  &(VkImageCopy){
                     .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                     .dstSubresource = { PLANE1, 0, 0, 1 },
                     .extent = { P, P, 1 } });
   barrier_transfer(cb);

   vkCmdCopyImageToBuffer(cb, single[0].img, VK_IMAGE_LAYOUT_GENERAL, readback.buf, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = P,
                             .bufferImageHeight = P,
                             .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                             .imageExtent = { P, P, 1 } });
   barrier_transfer(cb);

   struct Buf readback2;
   create_buf(&readback2, plane_bytes, true);
   vkCmdCopyImageToBuffer(cb, nv[1].img, VK_IMAGE_LAYOUT_GENERAL, readback2.buf, 1,
                          &(VkBufferImageCopy){
                             .bufferRowLength = P,
                             .bufferImageHeight = P,
                             .imageSubresource = { PLANE1, 0, 0, 1 },
                             .imageExtent = { P, P, 1 } });
   CHECK(vkEndCommandBuffer(cb));
   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   uint64_t bad = 0;
   for (VkDeviceSize i = 0; i < plane_bytes; i++) {
      if (((uint8_t *) readback.map)[i] != pattern[i])
         bad++;
      if (((uint8_t *) readback2.map)[i] != pattern[i])
         bad++;
   }
   if (bad) {
      printf("VERIFY=FAIL shape=%s bad=%" PRIu64 " of %" PRIu64 " bytes\n",
             r16 ? "r16" : "r8g8", bad, plane_bytes * 2);
      return 1;
   }

   /* Timestamped query for the GPU side, if the queue supports it. */
   VkQueryPool query = VK_NULL_HANDLE;
   int timestamps = 0;
   if (props.limits.timestampComputeAndGraphics) {
      CHECK(vkCreateQueryPool(device,
                              &(VkQueryPoolCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                 .queryCount = 2 },
                              NULL, &query));
      timestamps = 1;
   }

   VkCommandBuffer timed_cb;
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &timed_cb));
   CHECK(vkBeginCommandBuffer(timed_cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));
   if (timestamps)
      vkCmdWriteTimestamp(timed_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 0);
   vkCmdCopyImage(timed_cb, nv[0].img, VK_IMAGE_LAYOUT_GENERAL, single[0].img,
                  VK_IMAGE_LAYOUT_GENERAL, 1,
                  &(VkImageCopy){
                     .srcSubresource = { PLANE1, 0, 0, 1 },
                     .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                     .extent = { P, P, 1 } });
   vkCmdCopyImage(timed_cb, single[1].img, VK_IMAGE_LAYOUT_GENERAL, nv[1].img,
                  VK_IMAGE_LAYOUT_GENERAL, 1,
                  &(VkImageCopy){
                     .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                     .dstSubresource = { PLANE1, 0, 0, 1 },
                     .extent = { P, P, 1 } });
   if (timestamps)
      vkCmdWriteTimestamp(timed_cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 1);
   CHECK(vkEndCommandBuffer(timed_cb));

   uint64_t *cpu = calloc(iters, sizeof(*cpu));
   uint64_t *gpu = calloc(iters, sizeof(*gpu));
   if (!cpu || !gpu)
      return 1;

   uint32_t recorded = 0;
   for (uint32_t i = 0; i < warmup + iters; i++) {
      if (timestamps)
         vkResetQueryPool(device, query, 0, 2);
      uint64_t t0 = now_ns();
      CHECK(vkQueueSubmit(queue, 1,
                          &(VkSubmitInfo){
                             .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                             .commandBufferCount = 1,
                             .pCommandBuffers = &timed_cb },
                          VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
      uint64_t t1 = now_ns();
      if (i >= warmup) {
         cpu[recorded] = t1 - t0;
         if (timestamps) {
            uint64_t ts[2];
            CHECK(vkGetQueryPoolResults(device, query, 0, 2, sizeof(ts), ts,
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

   printf("device=%s workload=nv12-plane1-%s shape=%s w=%u plane=%ux%u bytes=%" PRIu64
          " iters=%u warmup=%u timestamps=%d\n",
          props.deviceName, r16 ? "r16" : "r8g8", r16 ? "r16" : "r8g8", W, P, P,
          plane_bytes, iters, warmup, timestamps);
   printf("verify=byte-exact mem_nv12=%" PRIu64 ",%" PRIu64 " mem_single=%" PRIu64 ",%" PRIu64
          "\n",
          (uint64_t) nv[0].size, (uint64_t) nv[1].size, (uint64_t) single[0].size,
          (uint64_t) single[1].size);
   printf("cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(cpu, recorded, 50), percentile(cpu, recorded, 5),
          percentile(cpu, recorded, 95));
   printf("gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
          percentile(gpu, recorded, 50), percentile(gpu, recorded, 5),
          percentile(gpu, recorded, 95));
   for (uint32_t i = 0; i < recorded; i++)
      printf("iter=%u gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 "\n", i, gpu[i], cpu[i]);

   free(cpu);
   free(gpu);
   vkDestroyDevice(device, NULL);
   vkDestroyInstance(instance, NULL);
   return 0;
}
