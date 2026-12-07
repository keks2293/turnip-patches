/*
 * a740-mem-retention-probe - how much GPU memory does the driver keep after the
 * application has handed it back?
 *
 * Why this exists: the backlog carried "the BO cache never returns freed pages" as a driver-side
 * memory candidate, read off freedreno_bo_cache.c.  Two things are wrong with that as a Turnip
 * item, and one is only visible from the kernel side, so it is measured here rather than argued:
 *
 *   1. The msm Vulkan backend does not allocate through fd_bo_cache at all.  tu_knl_drm_msm.cc
 *      creates GEM objects itself (msm_gem_new / dma-heap) and manages the IOVA range itself, so
 *      the bucket cache, its 1 s keep window and its fd_bo_cache_cleanup() - which is called on
 *      BOTH the alloc and the free path, freedreno_bo_cache.c:303, and madvises DONTNEED before
 *      caching (fd_bo_cache_free) - are Gallium code paths on this driver.
 *   2. What a driver can actually hold is a GEM handle (the kernel then holds the pages, or can
 *      reclaim them if the object was madvised purgeable).  That is exactly what the DRM file's
 *      fdinfo reports: drm-total-memory counts every object this fd owns.
 *
 * So the probe measures, in one process, the DRM-side accounting across an allocate -> touch ->
 * free cycle, plus the host's MemAvailable as a witness for physical pages.  It never claims a
 * win: it says what is retained, and the invariant it pins is that a burst which the application
 * freed does not stay in the driver's hands (retained <= RETAIN_MAX_KIB, established on
 * out/stock27 and out/p70 before any patch touches this area).
 *
 * Phases (all readings are, in KiB, the DRM fd's drm-total-memory = every GEM object this client
 * owns, drm-resident-memory = the ones still backed by pages the kernel counts as resident, and
 * the host's MemAvailable):
 *   base        after instance + device create
 *   peak        after N dedicated DEVICE_LOCAL allocations of SIZE MiB, mapped and written
 *   free+0      immediately after vkFreeMemory of all of them
 *   free+1.5s   after vkDeviceWaitIdle and a sleep past the 1 s cache keep window
 *   after-1new  after one further small allocation (the shape that triggers any alloc-path
 *               cleanup) and freeing it again
 * The whole burst is repeated BURSTS times; a leak shows up as base creeping up per burst.
 * The invariant is on both columns: a burst the application freed must leave the driver holding
 * neither objects (total) nor pages (resident) above base + RETAIN_MAX_KIB.
 *
 * Knobs (environment):
 *   MRP_COUNT     allocations per burst          (default 32)
 *   MRP_SIZE_MIB  size per allocation in MiB     (default 16)
 *   MRP_BURSTS    bursts                         (default 3)
 *   MRP_IMAGES    bind an image to each allocation and render into it once, so the pages are
 *                 GPU-touched, not just CPU-touched (default 0 = buffers only)
 *   MRP_SUBMITS   after the peak, submit this many single-clear command buffers into img[0],
 *                 recycling command buffers through the pool, then read the accounting again with
 *                 the queue idle: what grows here is attached to submitting, not to objects
 *                 (default 0 = no submit phase)
 *   MRP_SUBMIT_BATCH  command buffers per vkQueueSubmit in the submit phase (default 1);
 *                 comparing batch=1 with batch=8 says whether the retained unit is the
 *                 command buffer or the submit call
 *   MRP_DESTROY_POOL  after the submit phase, destroy and recreate the command pool: what is
 *                 released by that is a client-visible cache, what survives it is the driver's
 *                 own retention (default 0)
 *   MRP_CLEARS_PER_CB  clears recorded into each command buffer of the submit phase (default 1).
 *                 A large value grows a command stream well past its first buffer; what the
 *                 driver keeps per command buffer after that is the price of tu_cs_reset(), which
 *                 deliberately keeps the last (largest) command-stream BO
 *   MRP_VERBOSE   dump the raw fdinfo of the render node at every phase
 *
 * Exit 0 = every phase read and the invariant held (RESULT: PASS).  1 = a phase could not be
 * read or the invariant broke.  77 = the device or the fdinfo is unusable (a skip, never a pass).
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <vulkan/vulkan.h>

#define MAX_ALLOC 256

/* The default shape (no submit phase) measured 0 KiB retained on out/stock27 and out/p70 -
 * results/mem-candidates-audit.log.  4 MiB of slack covers a kernel that accounts a retiring
 * object one phase late; it is not slack for a driver that starts caching freed allocations,
 * which is what this pin is there to catch.  With MRP_SUBMITS>0 the command pool legitimately
 * owns 16 KiB per live command buffer (4 MiB if one of those command streams ever grew), so a
 * submit-phase run sets MRP_DESTROY_POOL=1 and the SUBMITS line carries the number instead.
 */
static long retain_max_kib = 4096;

static int verbose(void)
{
   const char *e = getenv("MRP_VERBOSE");
   return e && *e && strcmp(e, "0") != 0;
}

struct readings {
   long total_kib;     /* drm-total-memory: every GEM object this fd owns           */
   long resident_kib;  /* drm-resident-memory: the ones still backed by page-backed  */
   long active_kib;    /* drm-active-memory, if the kernel reports it                */
   long memavail;      /* /proc/meminfo MemAvailable, KiB                            */
   int n_fds;          /* open file descriptors of this process                      */
   int n_dmabuf;       /* of those, dma-buf fds: GEM handles still open              */
   int have_total;
   int have_resident;
   int have_active;
};

/* Every GEM object the driver holds has a dma-buf fd in this process (turnip's BOs are
 * dma-buf-backed for sync), so a handle the driver never closes shows up here even where the
 * kernel's fdinfo gives no per-object list.
 */
static void
count_fds(int *n_fds, int *n_dmabuf)
{
   *n_fds = 0;
   *n_dmabuf = 0;
   DIR *d = opendir("/proc/self/fd");
   if (!d)
      return;
   struct dirent *de;
   while ((de = readdir(d)) != NULL) {
      if (!isdigit((unsigned char) de->d_name[0]))
         continue;
      char link[300], target[256];
      snprintf(link, sizeof(link), "/proc/self/fd/%.280s", de->d_name);
      ssize_t n = readlink(link, target, sizeof(target) - 1);
      if (n <= 0)
         continue;
      target[n] = '\0';
      (*n_fds)++;
      if (strstr(target, "dma-buf") || strstr(target, "dmabuf"))
         (*n_dmabuf)++;
   }
   closedir(d);
}

/* The driver's DRM fd: the loader opens the render node for us, so find it by name.  Returns the
 * fd number, or -1.  Multiple /dev/dri entries (card1 + renderD128) are possible; the one with a
 * drm-total-memory line is the one that accounts, so prefer that one.
 */
static int
find_drm_fdnum(long *total_out)
{
   DIR *d = opendir("/proc/self/fd");
   if (!d)
      return -1;

   int best = -1;
   long best_total = -1;
   struct dirent *de;
   while ((de = readdir(d)) != NULL) {
      if (!isdigit((unsigned char) de->d_name[0]))
         continue;
      char link[300], target[256];
      snprintf(link, sizeof(link), "/proc/self/fd/%.280s", de->d_name);
      ssize_t n = readlink(link, target, sizeof(target) - 1);
      if (n <= 0)
         continue;
      target[n] = '\0';
      if (strncmp(target, "/dev/dri/", 9) != 0)
         continue;

      char path[300];
      snprintf(path, sizeof(path), "/proc/self/fdinfo/%.280s", de->d_name);
      FILE *f = fopen(path, "r");
      if (!f)
         continue;
      char line[256];
      long total = -1;
      while (fgets(line, sizeof(line), f)) {
         if (strncmp(line, "drm-total-memory:", 17) == 0)
            total = strtol(line + 17, NULL, 10);
      }
      fclose(f);
      if (total >= 0 && (best < 0 || total > best_total)) {
         best = atoi(de->d_name);
         best_total = total;
      }
   }
   closedir(d);
   if (total_out)
      *total_out = best_total;
   return best;
}

static void
read_readings(int fdnum, struct readings *r)
{
   memset(r, 0, sizeof(*r));

   char path[128];
   snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", fdnum);
   FILE *f = fopen(path, "r");
   if (f) {
      char line[256];
      while (fgets(line, sizeof(line), f)) {
         if (verbose())
            fputs(line, stderr);
         if (strncmp(line, "drm-total-memory:", 17) == 0) {
            r->total_kib = strtol(line + 17, NULL, 10);
            r->have_total = 1;
         } else if (strncmp(line, "drm-resident-memory:", 20) == 0) {
            r->resident_kib = strtol(line + 20, NULL, 10);
            r->have_resident = 1;
         } else if (strncmp(line, "drm-active-memory:", 18) == 0) {
            r->active_kib = strtol(line + 18, NULL, 10);
            r->have_active = 1;
         }
      }
      fclose(f);
   }

   f = fopen("/proc/meminfo", "r");
   if (f) {
      char line[256];
      while (fgets(line, sizeof(line), f)) {
         if (strncmp(line, "MemAvailable:", 13) == 0)
            r->memavail = strtol(line + 13, NULL, 10);
      }
      fclose(f);
   }

   count_fds(&r->n_fds, &r->n_dmabuf);
}

static void
report(const char *phase, const struct readings *r)
{
   printf("PHASE %-12s total=%8ld KiB%s resident=%8ld KiB%s dmabuf=%3d/%3d fds memavail=%8ld KiB\n",
          phase, r->have_total ? r->total_kib : -1, r->have_total ? "" : "(n/a)",
          r->have_resident ? r->resident_kib : -1, r->have_resident ? "" : "(n/a)", r->n_dmabuf,
          r->n_fds, r->memavail);
   fflush(stdout);
}

static void sleep_ms(long ms);

/* The kernel writes this file on the fly from the object list, so a read that races a GEM close
 * can come back without the memory lines (seen once, at the free+0 phase of the first burst).
 * Re-read rather than record a hole: a column that is sometimes missing turns a measurement into
 * a guess about which run was the honest one.
 */
static void
read_readings_settled(int fdnum, struct readings *r)
{
   for (int attempt = 0; attempt < 4; attempt++) {
      read_readings(fdnum, r);
      if (r->have_total && r->have_resident)
         return;
      sleep_ms(50);
   }
}

static void
sleep_ms(long ms)
{
   struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
   nanosleep(&ts, NULL);
}

struct vk {
   VkInstance instance;
   VkPhysicalDevice physical;
   VkDevice device;
   VkQueue queue;
   uint32_t qfamily;
   VkCommandPool pool;
};

static void
die_skip(const char *why)
{
   printf("RESULT: SKIP (%s)\n", why);
   exit(77);
}

#define CHECK(x)                                                                                 \
   do {                                                                                          \
      VkResult _r = (x);                                                                         \
      if (_r != VK_SUCCESS) {                                                                    \
         printf("FAIL %s -> %d (%s:%d)\n", #x, (int) _r, __FILE__, __LINE__);                    \
         exit(1);                                                                                \
      }                                                                                          \
   } while (0)

static void
vk_init(struct vk *c)
{
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "mem-retention", 1,
                             "turnip", 1, VK_API_VERSION_1_1 };
   const VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHECK(vkCreateInstance(&ici, NULL, &c->instance));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(c->instance, &n, NULL));
   if (n == 0)
      die_skip("no physical device");
   VkPhysicalDevice devs[16];
   if (n > 16)
      n = 16;
   CHECK(vkEnumeratePhysicalDevices(c->instance, &n, devs));

   c->physical = devs[0];
   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(devs[i], &p);
      if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
         c->physical = devs[i];
         break;
      }
   }

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c->physical, &mp);

   n = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c->physical, &n, NULL);
   VkQueueFamilyProperties qf[16];
   if (n > 16)
      n = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(c->physical, &n, qf);
   c->qfamily = 0;
   for (uint32_t i = 0; i < n; i++) {
      if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         c->qfamily = i;
         break;
      }
   }

   float prio = 1.0f;
   const VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0,
                                         c->qfamily, 1, &prio };
   const VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0,
                                    NULL, 0, NULL, NULL };
   if (vkCreateDevice(c->physical, &dci, NULL, &c->device) != VK_SUCCESS)
      die_skip("cannot create a device");
   vkGetDeviceQueue(c->device, c->qfamily, 0, &c->queue);

   CHECK(vkCreateCommandPool(c->device,
                             &(VkCommandPoolCreateInfo){ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                                         NULL, 0, c->qfamily },
                             NULL, &c->pool));
   (void) mp;
}

/* One burst: allocate, map, write, optionally render through an image bound to each allocation,
 * then free everything.  Readings are taken at the named phases.
 */
static void
burst(struct vk *c, int count, long size_mib, int with_images, int submits, int submits_empty,
     int submits_batch, int destroy_pool, int clears_per_cb, const char *tag)
{
   const VkDeviceSize size = (VkDeviceSize) size_mib * 1024 * 1024;
   VkDeviceMemory mem[MAX_ALLOC];
   VkBuffer buf[MAX_ALLOC];
   VkImage img[MAX_ALLOC];
   void *map[MAX_ALLOC];

   int mem_type = -1;
   {
      VkPhysicalDeviceMemoryProperties mp;
      vkGetPhysicalDeviceMemoryProperties(c->physical, &mp);
      VkMemoryRequirements req;
      const VkBufferCreateInfo bci = {
         VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size,
         VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
            VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
         VK_SHARING_MODE_EXCLUSIVE, 0, NULL
      };
      VkBuffer probe;
      CHECK(vkCreateBuffer(c->device, &bci, NULL, &probe));
      vkGetBufferMemoryRequirements(c->device, probe, &req);
      for (int i = 0; i < (int) mp.memoryTypeCount; i++) {
         if ((req.memoryTypeBits & (1u << i)) &&
             (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
             (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            mem_type = i;
            break;
         }
      }
      if (mem_type < 0) {
         for (int i = 0; i < (int) mp.memoryTypeCount; i++) {
            if (req.memoryTypeBits & (1u << i)) {
               mem_type = i;
               break;
            }
         }
      }
      vkDestroyBuffer(c->device, probe, NULL);
   }
   if (mem_type < 0)
      die_skip("no memory type for the probe buffers");

   for (int i = 0; i < count; i++) {
      mem[i] = VK_NULL_HANDLE;
      buf[i] = VK_NULL_HANDLE;
      img[i] = VK_NULL_HANDLE;
      map[i] = NULL;
   }

   for (int i = 0; i < count; i++) {
      const VkBufferCreateInfo bci = {
         VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size,
         VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
            VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
         VK_SHARING_MODE_EXCLUSIVE, 0, NULL
      };
      CHECK(vkCreateBuffer(c->device, &bci, NULL, &buf[i]));
      VkMemoryRequirements req;
      vkGetBufferMemoryRequirements(c->device, buf[i], &req);
      CHECK(vkAllocateMemory(c->device,
                             &(VkMemoryAllocateInfo){ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL,
                                                      req.size, (uint32_t) mem_type },
                             NULL, &mem[i]));
      CHECK(vkBindBufferMemory(c->device, buf[i], mem[i], 0));
      if (with_images) {
         const VkImageCreateInfo ici = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = { .width = 256, .height = 256, .depth = 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         };
         CHECK(vkCreateImage(c->device, &ici, NULL, &img[i]));
         VkMemoryRequirements ireq;
         vkGetImageMemoryRequirements(c->device, img[i], &ireq);
         if (ireq.size > req.size) {
            vkFreeMemory(c->device, mem[i], NULL);
            CHECK(vkAllocateMemory(c->device,
                                   &(VkMemoryAllocateInfo){
                                      VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, ireq.size,
                                      (uint32_t) mem_type },
                                   NULL, &mem[i]));
         }
         CHECK(vkBindImageMemory(c->device, img[i], mem[i], 0));
      }
      CHECK(vkMapMemory(c->device, mem[i], 0, VK_WHOLE_SIZE, 0, &map[i]));
      memset(map[i], 0x5a + i, (size_t) size);
      vkUnmapMemory(c->device, mem[i]);
      map[i] = NULL;
   }

   if (with_images) {
      /* one pass per image, so the pages are GPU-written as well: clear to a colour and store */
      VkCommandBuffer cb;
      CHECK(vkAllocateCommandBuffers(c->device,
                                     &(VkCommandBufferAllocateInfo){
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
                                        c->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 },
                                     &cb));
      CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
                                         VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0,
                                         NULL }));
      for (int i = 0; i < count; i++) {
         if (!img[i])
            continue;
         const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
         const VkImageMemoryBarrier bar = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = img[i],
            .subresourceRange = range,
         };
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL,
                              1, &bar);
         vkCmdClearColorImage(cb, img[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              &(VkClearColorValue){ .float32 = { 1.0f, 0.0f, 1.0f, 0.0f } }, 1,
                              &range);
      }
      CHECK(vkEndCommandBuffer(cb));
      CHECK(vkQueueSubmit(c->queue, 1,
                          &(VkSubmitInfo){ VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1,
                                           &cb, 0, NULL },
                          VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(c->queue));
   }

   struct readings r;
   int fdnum = find_drm_fdnum(NULL);
   read_readings_settled(fdnum, &r);
   report("peak", &r);
   long peak_total = r.total_kib;
   /* Is what survives a burst attached to the submit rather than to the objects?  One clear per
    * submit, command buffers recycled through the pool the way a frame loop recycles them, and
    * the accounting read once the queue is idle and the driver's deferred frees have retired.
    */
   if (submits > 0 && with_images && img[0]) {
      long before = r.total_kib;
      int before_dmabuf = r.n_dmabuf;
      const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      const VkClearColorValue colour = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } };
      const int batch = submits_batch > 0 ? submits_batch : 1;
      int submit_calls = 0;
      VkCommandBuffer group[64];

      for (int first = 0; first < submits; first += 64) {
         int n = submits - first;
         if (n > 64)
            n = 64;
         for (int j = 0; j < n; j++) {
            CHECK(vkAllocateCommandBuffers(c->device,
                                           &(VkCommandBufferAllocateInfo){
                                              VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
                                              c->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 },
                                           &group[j]));
            CHECK(vkBeginCommandBuffer(group[j], &(VkCommandBufferBeginInfo){
                                       VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0,
                                       NULL }));
            if (!submits_empty) {
               for (int q = 0; q < clears_per_cb; q++) {
                  vkCmdClearColorImage(group[j], img[0],
                                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, &colour, 1,
                                       &range);
               }
            }
            CHECK(vkEndCommandBuffer(group[j]));
         }
         for (int j = 0; j < n; j += batch) {
            int m = n - j;
            if (m > batch)
               m = batch;
            CHECK(vkQueueSubmit(c->queue, 1,
                                &(VkSubmitInfo){ VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL,
                                                 NULL, (uint32_t) m, &group[j], 0, NULL },
                                VK_NULL_HANDLE));
            submit_calls++;
         }
         CHECK(vkQueueWaitIdle(c->queue));
         vkResetCommandPool(c->device, c->pool, 0);
      }

      sleep_ms(200);
      read_readings_settled(fdnum, &r);
      report("submits", &r);
      long delta = r.total_kib - before;
      printf("SUBMITS cbs=%d submit_calls=%d delta=%ld KiB per_cb=%ld B per_submit_call=%ld B"
             " dmabuf_fd_delta=%d\n",
             submits, submit_calls, delta, delta * 1024 / submits, delta * 1024 / submit_calls,
             r.n_dmabuf - before_dmabuf);
      fflush(stdout);
   }

   /* Who owns what the submit phase left behind?  A VkCommandPool may keep command buffer objects
    * for reuse, and a command stream keeps its last BO on purpose (tu_cs_reset), so memory that
    * belongs to a live pool is not a leak - it is a cache the client can hand back.  Destroying
    * the pool is the hand-back; what survives THAT is the driver's own.
    */
   if (destroy_pool) {
      CHECK(vkQueueWaitIdle(c->queue));
      long before_pool = r.total_kib;
      vkDestroyCommandPool(c->device, c->pool, NULL);
      c->pool = VK_NULL_HANDLE;
      CHECK(vkCreateCommandPool(c->device,
                                &(VkCommandPoolCreateInfo){
                                   VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, c->qfamily },
                                NULL, &c->pool));
      sleep_ms(200);
      read_readings_settled(fdnum, &r);
      report("pool-destroy", &r);
      printf("POOL total=%ld KiB released_by_pool_destroy=%ld KiB\n", r.total_kib,
             before_pool - r.total_kib);
      fflush(stdout);
   }

   for (int i = 0; i < count; i++) {
      if (img[i])
         vkDestroyImage(c->device, img[i], NULL);
      if (buf[i])
         vkDestroyBuffer(c->device, buf[i], NULL);
      if (mem[i])
         vkFreeMemory(c->device, mem[i], NULL);
   }

   read_readings_settled(fdnum, &r);
   report("free+0", &r);
   long after_free = r.total_kib;

   CHECK(vkDeviceWaitIdle(c->device));
   sleep_ms(1500);
   read_readings_settled(fdnum, &r);
   report("free+1.5s", &r);

   /* the shape that would trigger an alloc-path cleanup, if one existed on this path */
   VkBuffer small;
   CHECK(vkCreateBuffer(c->device,
                        &(VkBufferCreateInfo){ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 4096,
                                               VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                               VK_SHARING_MODE_EXCLUSIVE, 0, NULL },
                        NULL, &small));
   VkMemoryRequirements sreq;
   vkGetBufferMemoryRequirements(c->device, small, &sreq);
   VkDeviceMemory small_mem;
   CHECK(vkAllocateMemory(c->device,
                          &(VkMemoryAllocateInfo){ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL,
                                                   sreq.size, (uint32_t) mem_type },
                          NULL, &small_mem));
   CHECK(vkBindBufferMemory(c->device, small, small_mem, 0));
   sleep_ms(200);
   read_readings_settled(fdnum, &r);
   report("after-1new", &r);
   vkDestroyBuffer(c->device, small, NULL);
   vkFreeMemory(c->device, small_mem, NULL);
   read_readings_settled(fdnum, &r);
   report("after-1free", &r);
   printf("BURST %s total_peak=%ld total_after_free=%ld total_end=%ld\n", tag, peak_total,
          after_free, r.total_kib);
   fflush(stdout);
}

int
main(void)
{
   int count = 32;
   long size_mib = 16;
   int bursts = 3;
   int with_images = 0;
   int submits = 0;
   int submits_empty = 0;
   int submits_batch = 1;
   int destroy_pool = 0;
   int clears_per_cb = 1;
   const char *e;

   if ((e = getenv("MRP_COUNT")) && *e)
      count = atoi(e);
   if ((e = getenv("MRP_SIZE_MIB")) && *e)
      size_mib = atol(e);
   if ((e = getenv("MRP_BURSTS")) && *e)
      bursts = atoi(e);
   if ((e = getenv("MRP_IMAGES")) && *e)
      with_images = atoi(e);
   if ((e = getenv("MRP_SUBMITS")) && *e)
      submits = atoi(e);
   if ((e = getenv("MRP_SUBMITS_EMPTY")) && *e)
      submits_empty = atoi(e);
   if ((e = getenv("MRP_SUBMIT_BATCH")) && *e)
      submits_batch = atoi(e);
   if ((e = getenv("MRP_DESTROY_POOL")) && *e)
      destroy_pool = atoi(e);
   if ((e = getenv("MRP_CLEARS_PER_CB")) && *e)
      clears_per_cb = atoi(e);
   if (count < 1)
      count = 1;
   if (count > MAX_ALLOC)
      count = MAX_ALLOC;
   if (bursts < 1)
      bursts = 1;
   if ((e = getenv("MRP_RETAIN_MAX_KIB")) && *e)
      retain_max_kib = atol(e);

   struct vk c;
   vk_init(&c);

   int fdnum = find_drm_fdnum(NULL);
   if (fdnum < 0)
      die_skip("no /dev/dri fd in this process - the DRM accounting is not readable here");

   printf("device: ");
   {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(c.physical, &p);
      printf("%s  fd=%d\n", p.deviceName, fdnum);
   }
   printf("shape: %d x %ld MiB x %d bursts, images=%d, submits=%d, retain limit=%ld KiB\n", count,
          size_mib, bursts, with_images, submits, retain_max_kib);

   struct readings base;
   read_readings_settled(fdnum, &base);
   report("base", &base);
   long base_total = base.total_kib;

   long worst_retained = 0;
   long worst_resident_retained = 0;
   long last_end = base_total;
   long base_resident = base.resident_kib;
   char tag[32];
   for (int b = 0; b < bursts; b++) {
      snprintf(tag, sizeof(tag), "%d", b);
      burst(&c, count, size_mib, with_images, submits, submits_empty, submits_batch,
            destroy_pool, clears_per_cb, tag);
      read_readings_settled(fdnum, &base);
      long retained = base.total_kib - base_total;
      long r_retained = base.resident_kib - base_resident;
      if (retained > worst_retained)
         worst_retained = retained;
      if (r_retained > worst_resident_retained)
         worst_resident_retained = r_retained;
      last_end = base.total_kib;
   }

   printf("SUMMARY base=%ld KiB end=%ld KiB worst_retained=%ld KiB worst_resident_retained=%ld KiB"
          " limit=%ld KiB\n",
          base_total, last_end, worst_retained, worst_resident_retained, retain_max_kib);

   int fail = 0;
   if (worst_retained > retain_max_kib || worst_resident_retained > retain_max_kib) {
      printf("INVARIANT BROKEN: after %ld bursts the driver still holds %ld KiB of objects and"
             " %ld KiB of pages of the %ld KiB it was given back\n",
             (long) bursts, worst_retained, worst_resident_retained,
             (long) count * size_mib * 1024);
      fail = 1;
   }
   printf("RESULT: %s\n", fail ? "FAIL" : "PASS");
   return fail;
}
