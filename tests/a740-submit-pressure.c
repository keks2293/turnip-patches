/*
 * Driver-only submit pressure probe.  Allocates many live GEM BOs and submits a
 * tiny fill-buffer command buffer, reproducing the shape of the historical
 * "submit failed: -12 (Cannot allocate memory)" report (many BOs, few cmds).
 *
 * Usage: a740-submit-pressure <live-bo-count> [ballast-size] [hog-mib] [feature]
 * feature bits: 1=descriptor buffer, 2=occlusion query pool, 4=dep fill,
 *               8=dep BLIT, 16=many tiny clears
 * Example: a740-submit-pressure 1248 65536 2800 1
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <vulkan/vulkan.h>

#define CHECK(call, msg)                                                      \
   do {                                                                       \
      VkResult _r = (call);                                                    \
      if (_r != VK_SUCCESS) {                                                  \
         fprintf(stderr, "%s failed: %d\n", (msg), (int) _r);                  \
         return 1;                                                             \
      }                                                                        \
   } while (0)

static uint32_t
find_memory_type(const VkPhysicalDeviceMemoryProperties *props,
                 uint32_t requirements, VkMemoryPropertyFlags wanted)
{
   for (uint32_t i = 0; i < props->memoryTypeCount; i++) {
      if ((requirements & (1u << i)) &&
          (props->memoryTypes[i].propertyFlags & wanted) == wanted)
         return i;
   }
   return UINT32_MAX;
}

int
main(int argc, char **argv)
{
   uint32_t live_bos = argc > 1 ? (uint32_t) strtoul(argv[1], NULL, 0) : 1248;
   VkDeviceSize ballast_size = argc > 2 ? strtoull(argv[2], NULL, 0) : 65536;
   size_t hog_bytes = argc > 3 ? (size_t) strtoull(argv[3], NULL, 0) * 1048576ull : 0;
   unsigned features = argc > 4 ? (unsigned) strtoul(argv[4], NULL, 0) : 0;
   VkInstance instance = VK_NULL_HANDLE;
   VkDevice device = VK_NULL_HANDLE;
   VkQueue queue = VK_NULL_HANDLE;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkBuffer buffer = VK_NULL_HANDLE;
   VkDeviceMemory buffer_mem = VK_NULL_HANDLE;
   VkDeviceMemory *ballast = NULL;
   void *hog = NULL;
   VkQueryPool query_pool = VK_NULL_HANDLE;
   VkBuffer src_buffer = VK_NULL_HANDLE;
   VkDeviceMemory src_mem = VK_NULL_HANDLE;
   int ret = 1;

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-submit-pressure",
      .applicationVersion = VK_MAKE_VERSION(1, 0, 0),
      .pEngineName = "none",
      .engineVersion = VK_MAKE_VERSION(1, 0, 0),
      .apiVersion = VK_MAKE_VERSION(1, 0, 0),
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHECK(vkCreateInstance(&ici, NULL, &instance), "vkCreateInstance");

   uint32_t gpu_count = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &gpu_count, NULL),
         "vkEnumeratePhysicalDevices(count)");
   if (!gpu_count) {
      fprintf(stderr, "no Vulkan physical device\n");
      goto out;
   }
   VkPhysicalDevice gpus[8];
   gpu_count = gpu_count > 8 ? 8 : gpu_count;
   CHECK(vkEnumeratePhysicalDevices(instance, &gpu_count, gpus),
         "vkEnumeratePhysicalDevices");

   uint32_t queue_family = UINT32_MAX;
   VkPhysicalDeviceMemoryProperties mem_props;
   for (uint32_t i = 0; i < gpu_count; i++) {
      uint32_t qf_count = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qf_count, NULL);
      for (uint32_t j = 0; j < qf_count; j++) {
         VkQueueFamilyProperties props;
         vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qf_count, &props);
         if (props.queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            queue_family = j;
            break;
         }
      }
      if (queue_family != UINT32_MAX) {
         vkGetPhysicalDeviceMemoryProperties(gpus[i], &mem_props);
         break;
      }
   }
   if (queue_family == UINT32_MAX) {
      fprintf(stderr, "no graphics queue family\n");
      goto out;
   }

   float priority = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = queue_family,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   VkPhysicalDeviceDescriptorBufferFeaturesEXT desc_buf_features = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT,
      .descriptorBuffer = VK_TRUE,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = (features & 1) ? &desc_buf_features : NULL,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(gpus[0], &dci, NULL, &device), "vkCreateDevice");
   vkGetDeviceQueue(device, queue_family, 0, &queue);

   ballast = calloc(live_bos, sizeof(*ballast));
   if (!ballast) {
      fprintf(stderr, "calloc(%u ballast handles) failed\n", live_bos);
      goto out;
   }

   uint32_t ballast_type =
      find_memory_type(&mem_props, (uint32_t) -1,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (ballast_type == UINT32_MAX) {
      fprintf(stderr, "no device-local memory type\n");
      goto out;
   }

   for (uint32_t i = 0; i < live_bos; i++) {
      VkMemoryAllocateInfo ai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = ballast_size,
         .memoryTypeIndex = ballast_type,
      };
      VkResult r = vkAllocateMemory(device, &ai, NULL, &ballast[i]);
      if (r != VK_SUCCESS) {
         fprintf(stderr, "vkAllocateMemory failed at BO %u: %d\n", i, (int) r);
         goto out;
      }
      if ((i + 1) % 256 == 0)
         printf("allocated %u/%u BOs\n", i + 1, live_bos);
   }

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = 64,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(device, &bci, NULL, &buffer), "vkCreateBuffer");

   VkMemoryRequirements reqs;
   vkGetBufferMemoryRequirements(device, buffer, &reqs);
   uint32_t buffer_type = find_memory_type(&mem_props, reqs.memoryTypeBits,
                                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (buffer_type == UINT32_MAX) {
      fprintf(stderr, "no suitable fill-buffer memory type\n");
      goto out;
   }
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = buffer_type,
   };
   CHECK(vkAllocateMemory(device, &ai, NULL, &buffer_mem),
         "vkAllocateMemory(fill buffer)");
   CHECK(vkBindBufferMemory(device, buffer, buffer_mem, 0),
         "vkBindBufferMemory");

   if (features & 1) {
      VkBufferCreateInfo dbci = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = 256,
         .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT |
                  VK_BUFFER_USAGE_TRANSFER_DST_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      };
      CHECK(vkCreateBuffer(device, &dbci, NULL, &src_buffer),
            "vkCreateBuffer(descriptor buffer)");
      vkGetBufferMemoryRequirements(device, src_buffer, &reqs);
      uint32_t desc_type = find_memory_type(&mem_props, reqs.memoryTypeBits,
                                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      if (desc_type == UINT32_MAX) {
         fprintf(stderr, "no suitable descriptor-buffer memory type\n");
         goto out;
      }
      VkMemoryAllocateInfo dai = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = reqs.size,
         .memoryTypeIndex = desc_type,
      };
      CHECK(vkAllocateMemory(device, &dai, NULL, &src_mem),
            "vkAllocateMemory(descriptor buffer)");
      CHECK(vkBindBufferMemory(device, src_buffer, src_mem, 0),
            "vkBindBufferMemory(descriptor buffer)");
   }

   if (features & 2) {
      VkQueryPoolCreateInfo qpci = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_OCCLUSION,
         .queryCount = 1,
      };
      CHECK(vkCreateQueryPool(device, &qpci, NULL, &query_pool),
            "vkCreateQueryPool");
   }

   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = queue_family,
   };
   CHECK(vkCreateCommandPool(device, &cpci, NULL, &pool),
         "vkCreateCommandPool");

   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(device, &cbai, &cmd),
         "vkAllocateCommandBuffers");

   VkCommandBufferBeginInfo cbi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   };
   CHECK(vkBeginCommandBuffer(cmd, &cbi), "vkBeginCommandBuffer");
   if (query_pool)
      vkCmdBeginQuery(cmd, query_pool, 0, 0);
   vkCmdFillBuffer(cmd, buffer, 0, 64, 0xa5a5a5a5);
   if (query_pool)
      vkCmdEndQuery(cmd, query_pool, 0);
   CHECK(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

   if (hog_bytes) {
      hog = mmap(NULL, hog_bytes, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      if (hog == MAP_FAILED) {
         fprintf(stderr, "hog mmap failed for %zu bytes\n", hog_bytes);
         hog = NULL;
         goto out;
      }
      for (size_t offset = 0; offset < hog_bytes; offset += 4096)
         ((volatile char *) hog)[offset] = 1;
      printf("holding %zu MiB anonymous pages before submit\n",
             hog_bytes / 1048576);
   }

   printf("submitting with %u live ballast BOs, ballast size %llu\n",
          live_bos, (unsigned long long) ballast_size);
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cmd,
   };
   VkResult submit_result = vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
   if (submit_result != VK_SUCCESS) {
      fprintf(stderr, "vkQueueSubmit failed at %u BOs: %d\n",
              live_bos, (int) submit_result);
      ret = 2;
      goto out;
   }
   CHECK(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
   printf("PASS: %u BOs, ballast size %llu\n",
          live_bos, (unsigned long long) ballast_size);
   ret = 0;

out:
   if (hog)
      munmap(hog, hog_bytes);
   if (query_pool)
      vkDestroyQueryPool(device, query_pool, NULL);
   if (src_buffer)
      vkDestroyBuffer(device, src_buffer, NULL);
   if (src_mem)
      vkFreeMemory(device, src_mem, NULL);
   if (pool)
      vkDestroyCommandPool(device, pool, NULL);
   if (buffer)
      vkDestroyBuffer(device, buffer, NULL);
   if (buffer_mem)
      vkFreeMemory(device, buffer_mem, NULL);
   if (ballast) {
      for (uint32_t i = 0; i < live_bos; i++) {
         if (ballast[i])
            vkFreeMemory(device, ballast[i], NULL);
      }
      free(ballast);
   }
   if (device)
      vkDestroyDevice(device, NULL);
   if (instance)
      vkDestroyInstance(instance, NULL);
   return ret;
}
