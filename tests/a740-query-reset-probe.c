/*
 * Deterministic vkCmdResetQueryPool() packet-count and correctness probe.
 *
 * Timestamp query slots are one 64-bit available flag followed by one 64-bit
 * result.  The candidate zeroes both fields with one 6-dword CP_MEM_WRITE
 * per query instead of two 4-dword writes.  The probe first writes timestamps
 * so the slots contain live data, then resets them on the GPU and checks both
 * that the result is zero (VK_QUERY_RESULT_PARTIAL_BIT) and that the query is
 * no longer available (without PARTIAL).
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
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,       \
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
   if (end == value || *end || parsed == 0 || parsed > 4096)
      return fallback;
   return (uint32_t) parsed;
}

int
main(void)
{
   const uint32_t queries = env_u32("QUERIES", 16);

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-query-reset-probe",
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
      if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
          (queues[i].timestampValidBits > 0)) {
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

   VkQueryPoolCreateInfo qpci = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = queries,
   };
   VkQueryPool pool;
   CHECK(vkCreateQueryPool(dev, &qpci, NULL, &pool));

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool command_pool;
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &command_pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = command_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 2,
   };
   VkCommandBuffer cbs[2];
   CHECK(vkAllocateCommandBuffers(dev, &cbai, cbs));

   CHECK(vkBeginCommandBuffer(cbs[0], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   for (uint32_t i = 0; i < queries; i++)
      vkCmdWriteTimestamp(cbs[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool, i);
   CHECK(vkEndCommandBuffer(cbs[0]));

   CHECK(vkBeginCommandBuffer(cbs[1], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdResetQueryPool(cbs[1], pool, 0, queries);
   CHECK(vkEndCommandBuffer(cbs[1]));

   VkSubmitInfo write_submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cbs[0],
   };
   CHECK(vkQueueSubmit(queue, 1, &write_submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   uint64_t *results = calloc(queries, sizeof(*results));
   if (!results)
      return 1;
   CHECK(vkGetQueryPoolResults(dev, pool, 0, queries,
                               sizeof(uint64_t) * queries, results,
                               sizeof(uint64_t),
                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
   uint64_t nonzero_before = 0;
   for (uint32_t i = 0; i < queries; i++)
      nonzero_before += results[i] != 0;

   VkSubmitInfo reset_submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cbs[1],
   };
   CHECK(vkQueueSubmit(queue, 1, &reset_submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   memset(results, 0xa5, sizeof(uint64_t) * queries);
   CHECK(vkGetQueryPoolResults(dev, pool, 0, queries,
                               sizeof(uint64_t) * queries, results,
                               sizeof(uint64_t),
                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_PARTIAL_BIT));
   uint64_t bad_results = 0;
   for (uint32_t i = 0; i < queries; i++)
      bad_results += results[i] != 0;

   uint64_t bad_available = 0;
   for (uint32_t i = 0; i < queries; i++) {
      VkResult r = vkGetQueryPoolResults(dev, pool, i, 1, sizeof(uint64_t),
                                         results, sizeof(uint64_t),
                                         VK_QUERY_RESULT_64_BIT);
      bad_available += r != VK_NOT_READY;
   }

   printf("queries=%u nonzero_before=%llu bad_results=%llu bad_available=%llu\n",
          queries, (unsigned long long) nonzero_before,
          (unsigned long long) bad_results,
          (unsigned long long) bad_available);
   printf("RESULT: %s\n", bad_results == 0 && bad_available == 0 ? "PASS" : "FAIL");

   free(results);
   vkFreeCommandBuffers(dev, command_pool, 2, cbs);
   vkDestroyCommandPool(dev, command_pool, NULL);
   vkDestroyQueryPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return bad_results == 0 && bad_available == 0 ? 0 : 1;
}
