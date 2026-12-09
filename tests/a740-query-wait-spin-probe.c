/*
 * Query-wait spin probe: how much CPU time vkGetQueryPoolResults(WAIT) burns
 * while the GPU is still behind.
 *
 * The probe submits a known amount of copy work with a timestamp query pair
 * around it, and then calls vkGetQueryPoolResults() with VK_QUERY_RESULT_WAIT_BIT
 * immediately.  Nothing else is outstanding, so the wait lasts until the queue
 * reaches the last timestamp.  For each round it prints the wall time of the
 * call, the CPU time this thread spent inside it (getrusage RUSAGE_THREAD) and
 * the GPU time between the two timestamps.
 *
 * Before the sleep fix, user_us tracks wall_us and the core sits at 100%.
 * After it, user_us should collapse while wall_us stays the same within noise.
 *
 * Env: QWS_SIZE_MIB (default 64), QWS_COPIES (default 32), QWS_ROUNDS (7).
 */

#define _GNU_SOURCE
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                              \
   do {                                                                       \
      VkResult r_ = (x);                                                      \
      if (r_ != VK_SUCCESS) {                                                 \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,    \
                 (int) r_);                                                   \
         exit(1);                                                             \
      }                                                                       \
   } while (0)

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static uint64_t
thread_us(void)
{
   struct rusage ru;
   getrusage(RUSAGE_THREAD, &ru);
   return (uint64_t) ru.ru_utime.tv_sec * 1000000ull + ru.ru_utime.tv_usec;
}

static uint64_t
thread_sys_us(void)
{
   struct rusage ru;
   getrusage(RUSAGE_THREAD, &ru);
   return (uint64_t) ru.ru_stime.tv_sec * 1000000ull + ru.ru_stime.tv_usec;
}

static uint32_t
env_u32(const char *name, uint32_t fallback)
{
   const char *v = getenv(name);
   if (!v || !*v)
      return fallback;
   char *end = NULL;
   unsigned long n = strtoul(v, &end, 10);
   if (end == v || *end || n == 0 || n > 65536)
      return fallback;
   return (uint32_t) n;
}

static uint32_t
find_mem_type(VkPhysicalDeviceMemoryProperties *mp, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   return UINT32_MAX;
}

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
   return (x > y) - (x < y);
}

static uint64_t
median(uint64_t *v, uint32_t n)
{
   uint64_t *c = malloc(n * sizeof(*c));
   if (!c)
      return 0;
   memcpy(c, v, n * sizeof(*c));
   qsort(c, n, sizeof(*c), cmp_u64);
   uint64_t m = c[n / 2];
   free(c);
   return m;
}

int
main(void)
{
   uint32_t size_mib = env_u32("QWS_SIZE_MIB", 64);
   uint32_t copies = env_u32("QWS_COPIES", 32);
   uint32_t rounds = env_u32("QWS_ROUNDS", 7);
   VkDeviceSize size = (VkDeviceSize) size_mib << 20;

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-query-wait-spin-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance instance;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   }, NULL, &instance));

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

   uint32_t qf_count = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
   VkQueueFamilyProperties *qfs = calloc(qf_count, sizeof(*qfs));
   if (!qfs)
      return 1;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < qf_count; i++)
      if (qfs[i].queueFlags & VK_QUEUE_TRANSFER_BIT) {
         qf = i;
         break;
      }
   free(qfs);
   if (qf == UINT32_MAX) {
      fprintf(stderr, "FATAL no transfer queue\n");
      return 1;
   }

   float priority = 1.0f;
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &(VkDeviceQueueCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = qf,
         .queueCount = 1,
         .pQueuePriorities = &priority,
      },
   }, NULL, &dev));

   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   if (props.limits.timestampPeriod <= 0.0f) {
      fprintf(stderr, "FATAL no timestamp queries\n");
      return 1;
   }

   uint32_t dev_mem =
      find_mem_type(&mp, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   if (dev_mem == UINT32_MAX) {
      fprintf(stderr, "FATAL no device-local memory\n");
      return 1;
   }

   VkBuffer bufs[2];
   for (int i = 0; i < 2; i++) {
      CHECK(vkCreateBuffer(dev, &(VkBufferCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = size,
         .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                  VK_BUFFER_USAGE_TRANSFER_DST_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      }, NULL, &bufs[i]));
      VkMemoryRequirements req;
      vkGetBufferMemoryRequirements(dev, bufs[i], &req);
      VkDeviceMemory mem;
      CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo) {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = req.size,
         .memoryTypeIndex = dev_mem,
      }, NULL, &mem));
      CHECK(vkBindBufferMemory(dev, bufs[i], mem, 0));
   }

   VkQueryPool query;
   CHECK(vkCreateQueryPool(dev, &(VkQueryPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2,
   }, NULL, &query));

   VkCommandPool cmd_pool;
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   }, NULL, &cmd_pool));

   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = cmd_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &cb));

   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 0);
   for (uint32_t i = 0; i < copies; i++)
      vkCmdCopyBuffer(cb, bufs[0], bufs[1], 1, &(VkBufferCopy) {
         .srcOffset = 0,
         .dstOffset = 0,
         .size = size,
      });
   vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, query, 1);
   CHECK(vkEndCommandBuffer(cb));

   /* QWS_TIMEOUT=1: nothing is submitted, so the query stays unavailable and the
    * wait has to reach its timeout.  Proves the sleep loop still honours it and
    * shows what the timeout costs in CPU.
    */
   if (env_u32("QWS_TIMEOUT", 0)) {
      vkResetQueryPool(dev, query, 0, 2);
      uint64_t t0 = now_ns();
      uint64_t u0 = thread_us();
      VkResult r = vkGetQueryPoolResults(dev, query, 0, 2, sizeof(uint64_t),
                                        &(uint64_t){0}, sizeof(uint64_t),
                                        VK_QUERY_RESULT_64_BIT |
                                           VK_QUERY_RESULT_WAIT_BIT);
      uint64_t u1 = thread_us();
      uint64_t t1 = now_ns();
      printf("timeout_result=%d wall_us=%" PRIu64 " user_us=%" PRIu64 "\n",
             (int) r, (t1 - t0) / 1000, u1 - u0);
      return r == VK_TIMEOUT ? 0 : 1;
   }

   uint64_t *wall = calloc(rounds, sizeof(*wall));
   uint64_t *user = calloc(rounds, sizeof(*user));
   uint64_t *sys = calloc(rounds, sizeof(*sys));
   uint64_t *gpu = calloc(rounds, sizeof(*gpu));
   if (!wall || !user || !sys || !gpu)
      return 1;

   for (uint32_t r = 0; r < rounds; r++) {
      vkResetQueryPool(dev, query, 0, 2);
      CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo) {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cb,
      }, VK_NULL_HANDLE));

      uint64_t t0 = now_ns();
      uint64_t u0 = thread_us();
      uint64_t s0 = thread_sys_us();
      uint64_t ts[2] = { 0, 0 };
      CHECK(vkGetQueryPoolResults(dev, query, 0, 2, sizeof(ts), ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT |
                                     VK_QUERY_RESULT_WAIT_BIT));
      uint64_t u1 = thread_us();
      uint64_t s1 = thread_sys_us();
      uint64_t t1 = now_ns();

      wall[r] = (t1 - t0) / 1000;
      user[r] = u1 - u0;
      sys[r] = s1 - s0;
      gpu[r] = (uint64_t) ((double) (ts[1] - ts[0]) * props.limits.timestampPeriod) / 1000;

      if (ts[1] < ts[0]) {
         fprintf(stderr, "FATAL timestamp order broken\n");
         return 1;
      }
      printf("round=%u wall_us=%" PRIu64 " user_us=%" PRIu64 " sys_us=%" PRIu64
             " gpu_us=%" PRIu64 "\n", r, wall[r], user[r], sys[r], gpu[r]);
   }

   printf("device=%s size_mib=%u copies=%u rounds=%u\n", props.deviceName,
          size_mib, copies, rounds);
   printf("wall_us median=%" PRIu64 " user_us median=%" PRIu64
          " sys_us median=%" PRIu64 " gpu_us median=%" PRIu64 "\n",
          median(wall, rounds), median(user, rounds), median(sys, rounds),
          median(gpu, rounds));
   return 0;
}
