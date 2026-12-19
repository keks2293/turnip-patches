/*
 * Clear-bandwidth A/B vehicle for the UBWC compat rows 0011/0012 add.
 *
 * The claim those patches make for a vkd3d workload is that format lists
 * which used to lose UBWC (the TYPELESS _SFLOAT classes, R16_*, packed
 * 10-bit) now keep the compressed path, and a uniform vkCmdClearColorImage()
 * on a UBWC image is a metadata write instead of a full-surface data write.
 * This bench prices exactly that one facet on the device: N repeated clears
 * of one large list image, each bracketed by timestamp queries, with a
 * by-region dependency barrier between clears so every shape stays defined
 * (AGENTS.md, "Probes and defences stay inside the Specification").
 *
 * It prints the run-ab-bench.sh contract lines: "gpu_ns median=" per case
 * and a gpu_clock line via scripts/gpu-clock-wrap.py's environment.
 *
 * Cases (env CPW_CASE, default both):
 *   0  R32G32B32A32_SFLOAT + {UINT,SINT,SFLOAT} list, 1024x1024  (0012)
 *   1  R16_UNORM          + {UINT,SINT,UNORM}  list, 1024x1024  (0011)
 *
 * On a line without 0011/0012 the list image is linear and the clear is a
 * data write; on one with them the same image keeps UBWC.  The delta is the
 * patch's clear-traffic saving, nothing else.  This is a synthetic proxy
 * for the vkd3d gain, not a game measurement.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 1024
#define H 1024
#define ITERS 960 /* ~10 ms of clear work per submit: long enough for the
                   * GPU clock ramp the A/B's clock rule requires */
#define WARMUP 8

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

struct bench_case {
   const char *name;
   VkFormat base;
   VkFormat list[3];
   uint32_t nlist;
};

static const struct bench_case bcases[] = {
   {"R32G32B32A32_SFLOAT+int-list", VK_FORMAT_R32G32B32A32_SFLOAT,
    {VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT,
     VK_FORMAT_R32G32B32A32_SFLOAT}, 3},
   {"R16_UNORM+int-list", VK_FORMAT_R16_UNORM,
    {VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16_UNORM}, 3},
};

static void
run_case(const struct bench_case *c, uint32_t w, uint32_t h)
{
   VkImageFormatListCreateInfo li = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .viewFormatCount = c->nlist,
      .pViewFormats = c->list,
   };
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &li,
      .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = c->base,
      .extent = {w, h, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage im;
   CHECK(vkCreateImage(device, &ici, NULL, &im));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, im, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory(req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(device, &ai, NULL, &mem));
   CHECK(vkBindImageMemory(device, im, mem, 0));

   VkQueryPool qp;
   VkQueryPoolCreateInfo qpci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2 * ITERS,
   };
   CHECK(vkCreateQueryPool(device, &qpci, NULL, &qp));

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

   VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
   VkImageMemoryBarrier to_dst = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = 0,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .image = im,
      .subresourceRange = range,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &to_dst);

   VkClearColorValue cv = {.float32 = {0.25f, -1.5f, 3.75f, 0.125f}};
   for (int i = 0; i < ITERS; i++) {
      if (i) {
         /* WAW ordering between clears, by region: the shapes stay defined
          * without paying a full-surface flush between them. */
         VkImageMemoryBarrier waw = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .image = im,
            .subresourceRange = range,
         };
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_DEPENDENCY_BY_REGION_BIT, 0, NULL, 0, NULL,
                              1, &waw);
      }
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 2 * i);
      vkCmdClearColorImage(cb, im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           &cv, 1, &range);
      vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 2 * i + 1);
   }
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   uint64_t ts[2 * ITERS];
   CHECK(vkGetQueryPoolResults(device, qp, 0, 2 * ITERS, sizeof(ts), ts,
                               sizeof(ts[0]),
                               VK_QUERY_RESULT_64_BIT |
                                  VK_QUERY_RESULT_WAIT_BIT));

   /* warmup + median/p5/p95 of the per-clear spans */
   uint64_t sp[ITERS - WARMUP];
   for (int i = WARMUP; i < ITERS; i++)
      sp[i - WARMUP] = ts[2 * i + 1] - ts[2 * i];
   for (int a = 0; a < (int)(sizeof(sp) / sizeof(sp[0])) - 1; a++)
      for (int b = a + 1; b < (int)(sizeof(sp) / sizeof(sp[0])); b++)
         if (sp[b] < sp[a]) {
            uint64_t t = sp[a];
            sp[a] = sp[b];
            sp[b] = t;
         }
   int n = sizeof(sp) / sizeof(sp[0]);
   uint64_t sum = 0;
   for (int i = 0; i < n; i++)
      sum += sp[i];
   printf("case=%s device=%s extent=%ux%u iters=%d\n", c->name, "Turnip", w, h, n + WARMUP);
   printf("gpu_ns median=%llu p5=%llu p95=%llu mean=%llu\n",
          (unsigned long long)sp[n / 2],
          (unsigned long long)sp[(int)(n * 0.05)],
          (unsigned long long)sp[(int)(n * 0.95) - 1],
          (unsigned long long)(sum / n));
   fflush(stdout);

   vkDestroyQueryPool(device, qp, NULL);
   vkFreeCommandBuffers(device, pool, 1, &cb);
   vkFreeMemory(device, mem, NULL);
   vkDestroyImage(device, im, NULL);
}

int
main(void)
{
   const char *only = getenv("CPW_CASE");
   int want = only ? atoi(only) : -1;
   /* CPW_W/CPW_H scale the surface: a 1024x1024 R16 clear is ~0.7 us, too
    * small for the A/B's top-pstate clock rule to settle. */
   const char *ew = getenv("CPW_W"), *eh = getenv("CPW_H");
   uint32_t bw = ew ? (uint32_t)atoi(ew) : W;
   uint32_t bh = eh ? (uint32_t)atoi(eh) : H;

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

   uint32_t qn = 8;
   VkQueueFamilyProperties qprops[8];
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qprops);
   for (uint32_t i = 0; i < qn; i++)
      if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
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
      .enabledExtensionCount = 0,
   };
   CHECK(vkCreateDevice(phys, &dci, NULL, &device));
   vkGetDeviceQueue(device, queue_family, 0, &queue);

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = queue_family,
   };
   CHECK(vkCreateCommandPool(device, &cpi, NULL, &pool));

   for (size_t i = 0; i < sizeof(bcases) / sizeof(bcases[0]); i++)
      if (want < 0 || (int)i == want)
         run_case(&bcases[i], bw, bh);

   vkDeviceWaitIdle(device);
   return 0;
}
