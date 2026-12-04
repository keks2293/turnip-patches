/*
 * Deterministic vkCmdCopyBuffer2() multi-region correctness probe.
 *
 * Turnip chooses one common blit format for all regions of a
 * vkCmdCopyBuffer2(), but historically re-emitted the A2D setup and teardown
 * once per region.  This probe exercises N disjoint regions in one command
 * and checks that the setup hoist preserves bytes and untouched gaps.
 *
 * REGIONS (default 16), REGION_SIZE (default 4096) and OFFSET (0, 4 or 1)
 * are set through the environment.  OFFSET is applied to every region so the
 * common block size becomes 16, 4 or 1 bytes respectively.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

int
main(void)
{
   const uint32_t regions = env_u32("REGIONS", 16);
   const uint32_t region_size = env_u32("REGION_SIZE", 4096);
   const uint32_t offset = env_u32("OFFSET", 0);

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-copy-buffer-regions-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));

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
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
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

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t host_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if ((flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
         host_mem = i;
         break;
      }
   }
   if (host_mem == UINT32_MAX)
      return 1;

   const VkDeviceSize stride = region_size + 64;
   const VkDeviceSize buf_size = (VkDeviceSize) regions * stride + 64;
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = buf_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer src, dst;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &src));
   CHECK(vkCreateBuffer(dev, &bci, NULL, &dst));

   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, src, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = host_mem,
   };
   VkDeviceMemory src_mem, dst_mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &src_mem));
   CHECK(vkBindBufferMemory(dev, src, src_mem, 0));
   CHECK(vkAllocateMemory(dev, &mai, NULL, &dst_mem));
   CHECK(vkBindBufferMemory(dev, dst, dst_mem, 0));

   uint8_t *src_map, *dst_map;
   CHECK(vkMapMemory(dev, src_mem, 0, VK_WHOLE_SIZE, 0, (void **) &src_map));
   CHECK(vkMapMemory(dev, dst_mem, 0, VK_WHOLE_SIZE, 0, (void **) &dst_map));
   memset(src_map, 0, (size_t) req.size);
   memset(dst_map, 0xa5, (size_t) req.size);
   for (uint32_t i = 0; i < regions; i++) {
      uint8_t *p = src_map + (size_t) i * stride + offset;
      for (uint32_t j = 0; j < region_size; j++)
         p[j] = (uint8_t) ((i * 37u + j * 11u) & 0xffu);
   }

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));

   VkCopyBufferInfo2 copy = {
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
      .srcBuffer = src,
      .dstBuffer = dst,
      .regionCount = regions,
   };
   VkBufferCopy2 *copies = calloc(regions, sizeof(*copies));
   if (!copies)
      return 1;
   for (uint32_t i = 0; i < regions; i++) {
      copies[i].sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2;
      copies[i].srcOffset = (VkDeviceSize) i * stride + offset;
      copies[i].dstOffset = (VkDeviceSize) i * stride + offset;
      copies[i].size = region_size;
   }
   copy.pRegions = copies;

   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdCopyBuffer2(cb, &copy);
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   uint64_t bad_region = 0, bad_gap = 0;
   for (uint32_t i = 0; i < regions; i++) {
      const uint8_t *s = src_map + (size_t) i * stride + offset;
      const uint8_t *d = dst_map + (size_t) i * stride + offset;
      for (uint32_t j = 0; j < region_size; j++)
         bad_region += s[j] != d[j];
      for (uint32_t j = 0; j < 64; j++) {
         uint8_t expected = 0xa5;
         if (j >= offset && j < offset + region_size)
            continue;
         /* The gap before this region, if any, must be untouched. */
         const uint8_t *g = dst_map + (size_t) i * stride + j;
         bad_gap += *g != expected;
      }
   }

   printf("regions=%u region_size=%u offset=%u buf_size=%llu\n", regions,
          region_size, offset, (unsigned long long) buf_size);
   printf("bad_region=%llu bad_gap=%llu => %s\n",
          (unsigned long long) bad_region, (unsigned long long) bad_gap,
          bad_region == 0 && bad_gap == 0 ? "PASS" : "FAIL");
   printf("RESULT: %s\n", bad_region == 0 && bad_gap == 0 ? "PASS" : "FAIL");

   free(copies);
   vkDestroyBuffer(dev, dst, NULL);
   vkDestroyBuffer(dev, src, NULL);
   vkFreeMemory(dev, dst_mem, NULL);
   vkFreeMemory(dev, src_mem, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return bad_region == 0 && bad_gap == 0 ? 0 : 1;
}
