/*
 * What one vkAllocateMemory + vkFreeMemory pair costs on this driver, A740.
 *
 * The Vulkan path allocates a fresh GEM object per memory object: tu_knl_drm_msm.cc calls
 * msm_common_gem_new() and msm_common_gem_close() and there is no reuse cache in front of
 * them (fd_bo_cache, which the GL driver uses, has no references anywhere under
 * src/freedreno/vulkan/ and never had - see docs/a740-driver-optimization-backlog.md).  So
 * the question "would a BO reuse cache pay?" reduces to two numbers:
 *
 *   - how many GEM_NEW/CLOSE pairs a frame issues (counted by the diagnostic driver build,
 *     scripts/bo-census.sh, out/diag-bo); and
 *   - what one pair costs, which is this probe.
 *
 * Their product is the ceiling: a reuse cache cannot save more than the ioctls it removes.
 * Its price is the other half - a GEM object owns its pages, so holding one back holds
 * physical memory, which is the ledger this driver is measured against
 * (results/mem-candidates-audit.log, worst_retained=0).
 *
 * Two memory types are measured because they are not the same work: device-local is the
 * WC/uncached type attachments come from, host-visible-cached-coherent is what command
 * streams and staging buffers use and it is additionally mmap'd by the driver on alloc.
 *
 * Touching the mapping is a separate knob: GEM_NEW only creates the object, the pages come
 * in on first touch, so an allocation and an allocation-with-usage are different prices and
 * a cache only removes the first.
 *
 *   MAC_ITERS=<n>     iterations per row (default 2000)
 *   MAC_SIZES=<list>  comma separated KiB sizes (default 4,16,64,256,1024)
 *   MAC_KINDS=<list>  device_local,host_cached (default both)
 *   MAC_TOUCH=<0|1>   write one byte of the mapping (or of a mapped copy) per iteration
 *   MAC_BATCH=<n>     allocate n objects, then free them (default 1: alloc/free pairs)
 *
 * Nothing is compared between arms here: the same binary run against two ICDs is the A/B.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                           \
   do {                                                                    \
      VkResult r_ = (x);                                                   \
      if (r_ != VK_SUCCESS) {                                              \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x, \
                 (int)r_);                                                 \
         exit(1);                                                          \
      }                                                                    \
   } while (0)

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;

static int64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (int64_t) ts.tv_sec * 1000000000ll + ts.tv_nsec;
}

static long
rss_kib(void)
{
   FILE *f = fopen("/proc/self/status", "r");
   if (!f)
      return -1;
   char line[256];
   long kib = -1;
   while (fgets(line, sizeof(line), f)) {
      if (strncmp(line, "VmRSS:", 6) == 0) {
         kib = atol(line + 6);
         break;
      }
   }
   fclose(f);
   return kib;
}

static int
cmp_i64(const void *a, const void *b)
{
   int64_t x = *(const int64_t *) a, y = *(const int64_t *) b;
   return x < y ? -1 : (x > y ? 1 : 0);
}

static int64_t
pct(const int64_t *v, uint32_t n, double p)
{
   if (!n)
      return 0;
   uint32_t i = (uint32_t) (p * (n - 1) + 0.5);
   return v[i];
}

static uint32_t
find_mem_type(VkMemoryPropertyFlags want, const char *label)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(phys, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   fprintf(stderr, "FATAL no memory type for %s (0x%x)\n", label, want);
   exit(1);
}

struct Row {
   const char *kind;
   VkMemoryPropertyFlags props;
};

/* One row: n iterations of (allocate MAC_BATCH objects, then free them).
 *
 * alloc_ns is the total time of the allocation calls, free_ns of the frees, and
 * touch_ns of the optional first-byte write.  With MAC_BATCH > 1 the pair structure of a
 * frame is imitated: a cache would remove both halves of the row's work, so what matters
 * is whether the free half stays cheap when nothing is freed until later.
 */
static void
run_row(const struct Row *row, uint64_t size_bytes, uint32_t iters,
        uint32_t batch, bool touch)
{
   const uint32_t mem_type = find_mem_type(row->props, row->kind);
   const bool host_visible =
      (row->props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;

   int64_t *alloc_t = malloc(iters * sizeof(*alloc_t));
   int64_t *free_t = malloc(iters * sizeof(*free_t));
   int64_t *touch_t = malloc(iters * sizeof(*touch_t));
   VkDeviceMemory *mems = calloc(batch, sizeof(*mems));

   const long rss0 = rss_kib();
   uint64_t touch_hits = 0;

   for (uint32_t it = 0; it < iters; it++) {
      int64_t t0 = now_ns();
      for (uint32_t b = 0; b < batch; b++) {
         CHECK(vkAllocateMemory(device,
                                &(VkMemoryAllocateInfo){
                                   .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = size_bytes,
                                   .memoryTypeIndex = mem_type },
                                NULL, &mems[b]));
      }
      int64_t t1 = now_ns();

      int64_t t2 = t1;
      if (touch) {
         /* Only host-visible memory can be written; a device-local object has no
          * mapping, which is the point of measuring the two kinds apart.
          */
         for (uint32_t b = 0; b < batch; b++) {
            if (!host_visible)
               continue;
            void *map = NULL;
            CHECK(vkMapMemory(device, mems[b], 0, VK_WHOLE_SIZE, 0, &map));
            ((volatile char *) map)[0] = (char) it;
            ((volatile char *) map)[size_bytes - 1] = (char) it;
            vkUnmapMemory(device, mems[b]);
            touch_hits++;
         }
         t2 = now_ns();
      }

      for (uint32_t b = 0; b < batch; b++)
         vkFreeMemory(device, mems[b], NULL);
      int64_t t3 = now_ns();

      alloc_t[it] = (t1 - t0) / (batch ? batch : 1);
      touch_t[it] = (t2 - t1) / (batch ? batch : 1);
      free_t[it] = (t3 - t2) / (batch ? batch : 1);
   }
   const long rss1 = rss_kib();

   qsort(alloc_t, iters, sizeof(*alloc_t), cmp_i64);
   qsort(free_t, iters, sizeof(*free_t), cmp_i64);
   qsort(touch_t, iters, sizeof(*touch_t), cmp_i64);

   printf("row kind=%-13s size_kib=%-6" PRIu64 " batch=%-3u touch=%d "
          "alloc_ns=%lld p5=%lld p95=%lld free_ns=%lld p5=%lld p95=%lld "
          "touch_ns=%lld pair_ns=%lld rss_kib=%ld\n",
          row->kind, size_bytes / 1024, batch, (int) touch,
          (long long) pct(alloc_t, iters, 0.5), (long long) pct(alloc_t, iters, 0.05),
          (long long) pct(alloc_t, iters, 0.95), (long long) pct(free_t, iters, 0.5),
          (long long) pct(free_t, iters, 0.05), (long long) pct(free_t, iters, 0.95),
          (long long) pct(touch_t, iters, 0.5),
          (long long) (pct(alloc_t, iters, 0.5) + pct(touch_t, iters, 0.5) +
                       pct(free_t, iters, 0.5)),
          rss1 - rss0);
   fflush(stdout);

   free(alloc_t);
   free(free_t);
   free(touch_t);
   free(mems);
   (void) touch_hits;
}

int
main(void)
{
   const uint32_t iters =
      getenv("MAC_ITERS") ? (uint32_t) atoi(getenv("MAC_ITERS")) : 2000u;
   const uint32_t batch =
      getenv("MAC_BATCH") ? (uint32_t) atoi(getenv("MAC_BATCH")) : 1u;
   const bool touch = getenv("MAC_TOUCH") ? atoi(getenv("MAC_TOUCH")) != 0 : false;

   uint64_t sizes_kib[8];
   uint32_t n_sizes = 0;
   const char *sizes = getenv("MAC_SIZES");
   if (sizes) {
      const char *p = sizes;
      while (*p && n_sizes < 8) {
         sizes_kib[n_sizes++] = strtoull(p, (char **) &p, 10);
         if (*p == ',')
            p++;
      }
   }
   if (!n_sizes) {
      static const uint64_t def[] = { 4, 16, 64, 256, 1024 };
      n_sizes = 5;
      for (uint32_t i = 0; i < n_sizes; i++)
         sizes_kib[i] = def[i];
   }

   bool want_dl = true, want_hc = true;
   const char *kinds = getenv("MAC_KINDS");
   if (kinds) {
      want_dl = strstr(kinds, "device_local") != NULL;
      want_hc = strstr(kinds, "host_cached") != NULL;
   }

   const VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-mem-alloc-cost",
      .apiVersion = VK_API_VERSION_1_1,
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
   VkPhysicalDeviceProperties props;
   for (uint32_t i = 0; i < n; i++) {
      vkGetPhysicalDeviceProperties(devs[i], &props);
      if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
         phys = devs[i];
         break;
      }
   }

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties qp[16];
   if (qn > 16)
      qn = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qp);
   uint32_t qfamily = 0;
   for (uint32_t i = 0; i < qn; i++) {
      if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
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

   printf("device=%s iters=%u batch=%u touch=%d\n", props.deviceName, iters, batch,
          (int) touch);

   static const struct Row rows[] = {
      { "device_local", VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT },
      { "host_cached",
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT },
   };

   for (uint32_t r = 0; r < 2; r++) {
      if (rows[r].kind[0] == 'd' && !want_dl)
         continue;
      if (rows[r].kind[0] == 'h' && !want_hc)
         continue;
      for (uint32_t s = 0; s < n_sizes; s++)
         run_row(&rows[r], sizes_kib[s] * 1024, iters, batch, touch);
   }

   printf("RESULT: OK\n");

   vkDestroyDevice(device, NULL);
   vkDestroyInstance(instance, NULL);
   return 0;
}
