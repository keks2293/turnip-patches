/*
 * Does 0013's deferred CCU clean for vkCmdCopyBufferToImage reach the reader?
 *
 * WHY THIS EXISTS
 *
 * 0013 fixes an A7XX visibility hole: the writes of CP_BLIT land in the CCU and a later blit reader
 * reads memory as it was before the copy.  Its form is deliberately lazy (tu_copy_buffer_to_image
 * _finish(), tu_clear_blit.cc:3248-3276):
 *
 *    cmd->state.cache.flush_bits |= TU_CMD_FLAG_CCU_CLEAN_COLOR | TU_CMD_FLAG_WAIT_FOR_IDLE;
 *
 * so a group of consecutive copies pays one clean at the next natural flush point.  The header
 * names the assumption: "a command buffer that ends here merges into the CCU clean that
 * tu_EndCommandBuffer() emits anyway".  This probe tests that sentence in every shape the spec
 * allows, and reads it against a driver without 0013 (out/stock27), which is where the fix's
 * correctness claim comes from.
 *
 * WHY THERE IS NO RENDER PASS IN HERE
 *
 * An earlier version of this probe recorded the copy inside a render pass instance and reported a
 * data loss.  That result was invalid: VUID-vkCmdCopyBufferToImage-renderpass says "This command
 * must only be called outside of a render pass instance" (same for vkCmdCopyImageToBuffer and every
 * other copy command, whose Command Properties table says Render Pass Scope: Outside).  So the
 * driver was never obliged to make the shape correct, and the two mechanisms the earlier probe
 * pointed at cannot fire in legal code either:
 *
 *   - state.pass is set in a secondary only when VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT
 *     is set (tu_cmd_buffer.cc:4728-4759); without the flag the else branch at :4780 leaves it NULL,
 *     so a secondary's tu_EndCommandBuffer() takes the flush block and the mark lands.
 *   - where state.pass *is* set, tu_CmdExecuteCommands() appends only draw_cs, by contract: "the
 *     secondary command buffer can only contain draws (with no state change before the first draw)"
 *     (tu_cmd_buffer.cc:6786) with assert(!secondary->cs.size) at :6791 to catch a build that
 *     breaks it.  A copy cannot be in such a secondary in the first place.
 *
 * What is left of that finding, and what this file therefore keeps: the lazy mark has to survive
 * command-buffer boundaries, because a legal copy -> dependency -> read chain crosses one more
 * often than not.  Note also that the release build cannot see the illegal shape at all - the check
 * behind :6791 is an assert - so nothing in the driver warns if an application does it.  No
 * validation layer is installed on this machine, so that gap is documented, not probed.
 *
 * WHAT IT RUNS
 *
 * Image X (B8G8R8A8_UNORM, VK_IMAGE_LAYOUT_GENERAL throughout) and three host-coherent buffers.
 * Before every case X is seeded, in its own submit, with LCG pattern B; the copy under test carries
 * pattern A.  A stale read therefore returns pattern B's first word, not zero and not a coincidence.
 * dst is pre-filled with 0x5a5a5a5a, so "the read never ran" is a third distinguishable answer.
 *
 * Arms.  "verdict" means the failure makes the process exit non-zero; "info" means the spec gives no
 * guarantee, so the number is recorded and not judged:
 *
 *   same-cb-barrier      copy A, pipeline barrier (TRANSFER -> TRANSFER), read, one command buffer.
 *                        Verdict: the guaranteed in-command-buffer chain.
 *   same-cb-nobarrier    the same with the barrier removed.  Info: commands in one command buffer
 *                        have no implicit order, so a stale read here is the application's problem.
 *                        It is the arm that shows whether 0013's mark alone is enough in practice.
 *   secondary-norp-barrier
 *                        copy recorded in a secondary with no RENDER_PASS_CONTINUE flag and no pass
 *                        in its inheritance info, executed by the primary, which then carries the
 *                        barrier and the read.  Verdict: this is the shape the audit called lost;
 *                        state.pass is NULL, so the clean must land at the secondary's
 *                        EndCommandBuffer, inside the primary's command stream.
 *   two-cb-one-submit    copy alone in the first command buffer; barrier and read in a second one;
 *                        both in one vkQueueSubmit.  Info: submissions carry no implicit dependency
 *                        between their command buffers, but this is the shape 0013's "merges into
 *                        the end-of-command-buffer clean" sentence is really about.
 *   two-submit-nobarrier copy in one submit, read in the next, no barrier anywhere.  Verdict: the
 *                        implicit dependency at the submit boundary guarantees the read starts after
 *                        the copy completes, so a stale value here means nothing on this driver made
 *                        the CCU writes visible - that is the strongest test of the fix.
 *   four-copies-barrier  four copies back to back, then barrier, then read.  Verdict, and the shape
 *                        0013 claims to make cheaper (one clean for four copies instead of four).
 *
 * HOW TO READ THE RESULT
 *
 * Run out/stock27 first: a probe that already fails there validates nothing (the lesson of candidate
 * 0052).  The pair is the evidence:
 *
 *   - stock27 fails a verdict arm, the patched line passes it: 0013 is a correctness fix with a
 *     reproducing shape, and the arms are its regression test.
 *   - both pass every verdict arm: the submit boundary or the barrier already covers it on this
 *     hardware, and 0013's claim is about packet count only, which scripts/a740-copy-gen2-bench or
 *     the region-record bench has to price.
 *   - both fail the same verdict arm: 0013 does not fix what it says it fixes, and the patch header
 *     needs correcting.
 *
 * Env: W, H, ITERS (default 8).  One GPU workload at a time.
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

#define SEED_A 0x12345678u
#define SEED_B 0x9abcdef0u

struct ctx {
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t qf;
   uint32_t host_mem, device_mem;
   VkCommandPool pool;
   uint32_t w, h;
   VkImage x;
   VkDeviceMemory x_mem;
   VkBuffer src, seed, dst;
   VkDeviceMemory src_mem, seed_mem, dst_mem;
   void *src_map, *dst_map, *seed_map;
   VkDeviceSize buf_size;
};

static uint32_t
env_u32(const char *name, uint32_t dflt)
{
   const char *v = getenv(name);
   return v && *v ? (uint32_t) strtoul(v, NULL, 0) : dflt;
}

/* Deterministic, no repeats in the first 2^16 words, so a stale word cannot match by luck. */
static void
fill_lcg(uint32_t *p, size_t words, uint32_t seed)
{
   uint32_t s = seed;
   for (size_t i = 0; i < words; i++) {
      s = s * 1664525u + 1013904223u;
      p[i] = s;
   }
}

static void
create_image(struct ctx *c, VkFormat format, VkImageUsageFlags usage,
             VkImage *image, VkDeviceMemory *mem)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = { c->w, c->h, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   CHECK(vkCreateImage(c->dev, &ici, NULL, image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(c->dev, *image, &req);
   CHECK(vkAllocateMemory(c->dev,
                          &(VkMemoryAllocateInfo) {
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = c->device_mem,
                          },
                          NULL, mem));
   CHECK(vkBindImageMemory(c->dev, *image, *mem, 0));
}

static VkBuffer
create_buffer(struct ctx *c, VkBufferUsageFlags usage, uint32_t mem_index,
              VkDeviceMemory *mem, void **map)
{
   VkBuffer buffer;
   CHECK(vkCreateBuffer(c->dev,
                        &(VkBufferCreateInfo) {
                           .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                           .size = c->buf_size,
                           .usage = usage,
                           .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                        },
                        NULL, &buffer));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(c->dev, buffer, &req);
   CHECK(vkAllocateMemory(c->dev,
                          &(VkMemoryAllocateInfo) {
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = mem_index,
                          },
                          NULL, mem));
   CHECK(vkBindBufferMemory(c->dev, buffer, *mem, 0));
   if (map)
      CHECK(vkMapMemory(c->dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
   return buffer;
}

static VkCommandBuffer
alloc_cb(struct ctx *c, VkCommandBufferLevel level)
{
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(c->dev,
                                  &(VkCommandBufferAllocateInfo) {
                                     .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = c->pool,
                                     .level = level,
                                     .commandBufferCount = 1,
                                  },
                                  &cb));
   return cb;
}

static VkCommandBuffer
begin_primary(struct ctx *c)
{
   VkCommandBuffer cb = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo) {
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                              }));
   return cb;
}

static void
begin_secondary_no_continue(struct ctx *c, VkCommandBuffer cb)
{
   /* No VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT and no pass: tu_BeginCommandBuffer leaves
    * state.pass NULL (:4780), so this secondary flushes its own state.cache at EndCommandBuffer.
    */
   const VkCommandBufferInheritanceInfo inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = VK_NULL_HANDLE,
      .subpass = 0,
   };
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo) {
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                 .pInheritanceInfo = &inherit,
                              }));
}

static VkBufferImageCopy
copy_region(struct ctx *c)
{
   return (VkBufferImageCopy) {
      .bufferOffset = 0,
      .bufferRowLength = c->w,
      .bufferImageHeight = c->h,
      .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
      .imageOffset = { 0, 0, 0 },
      .imageExtent = { c->w, c->h, 1 },
   };
}

static void
record_copy_b2i(struct ctx *c, VkCommandBuffer cb, VkBuffer src)
{
   VkBufferImageCopy region = copy_region(c);
   vkCmdCopyBufferToImage(cb, src, c->x, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
}

static void
record_copy_i2b(struct ctx *c, VkCommandBuffer cb, VkBuffer dst)
{
   VkBufferImageCopy region = copy_region(c);
   vkCmdCopyImageToBuffer(cb, c->x, VK_IMAGE_LAYOUT_GENERAL, dst, 1, &region);
}

/* The legal dependency between a TRANSFER write and a TRANSFER read, outside any pass. */
static void
record_barrier(struct ctx *c, VkCommandBuffer cb)
{
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = c->x,
                           .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                                 1, 0, 1 },
                        });
}

static void
submit_and_wait(struct ctx *c, uint32_t count, const VkCommandBuffer *cbs)
{
   /* submitCount counts VkSubmitInfo structures, not command buffers. */
   const VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = count,
      .pCommandBuffers = cbs,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));
}

/* Put pattern B in X, in a submit of its own, so every case starts from a known stale value. */
static void
seed_x(struct ctx *c)
{
   VkCommandBuffer cb = begin_primary(c);
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                           .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = c->x,
                           .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                                 1, 0, 1 },
                        });
   record_copy_b2i(c, cb, c->seed);
   CHECK(vkEndCommandBuffer(cb));
   submit_and_wait(c, 1, &cb);
   vkFreeCommandBuffers(c->dev, c->pool, 1, &cb);
}

struct case_desc {
   const char *name;
   uint32_t copies;
   bool copy_in_secondary;
   bool barrier;
   bool read_in_second_cb;   /* second command buffer, same submit */
   bool read_in_second_submit;
   bool informative_only;
};

struct verdict {
   uint32_t bad, first_got, first_want;
};

/* Compare the readback against the pattern the copy carried.  A dst still 0x5a5a5a5a means the read
 * itself never executed. */
static struct verdict
compare_dst(struct ctx *c)
{
   const uint32_t *got = c->dst_map;
   const uint32_t *want = c->src_map;
   struct verdict v = { 0, 0x5a5a5a5au, 0u };
   for (size_t i = 0; i < c->buf_size / 4; i++) {
      if (got[i] == want[i])
         continue;
      if (!v.bad) {
         v.first_got = got[i];
         v.first_want = want[i];
      }
      v.bad++;
   }
   return v;
}

static int
run_case(struct ctx *c, const struct case_desc *cd)
{
   seed_x(c);
   memset(c->dst_map, 0x5a, c->buf_size);

   VkCommandBuffer s1 = VK_NULL_HANDLE;
   if (cd->copy_in_secondary) {
      s1 = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
      begin_secondary_no_continue(c, s1);
      for (uint32_t i = 0; i < cd->copies; i++)
         record_copy_b2i(c, s1, c->src);
      CHECK(vkEndCommandBuffer(s1));
   }

   /* First command buffer: the writes. */
   VkCommandBuffer first = begin_primary(c);
   if (cd->copy_in_secondary) {
      vkCmdExecuteCommands(first, 1, &s1);
   } else {
      for (uint32_t i = 0; i < cd->copies; i++)
         record_copy_b2i(c, first, c->src);
   }
   if (!cd->read_in_second_cb && !cd->read_in_second_submit) {
      if (cd->barrier)
         record_barrier(c, first);
      record_copy_i2b(c, first, c->dst);
   }
   CHECK(vkEndCommandBuffer(first));

   int fails;

   if (cd->read_in_second_cb) {
      /* Second command buffer, same submit: the read. */
      VkCommandBuffer second = begin_primary(c);
      if (cd->barrier)
         record_barrier(c, second);
      record_copy_i2b(c, second, c->dst);
      CHECK(vkEndCommandBuffer(second));

      const VkCommandBuffer cbs[] = { first, second };
      submit_and_wait(c, 2, cbs);
      vkFreeCommandBuffers(c->dev, c->pool, 1, &second);
   } else if (cd->read_in_second_submit) {
      /* No barrier: the implicit dependency at the submit boundary is the only guarantee. */
      submit_and_wait(c, 1, &first);

      VkCommandBuffer second = begin_primary(c);
      record_copy_i2b(c, second, c->dst);
      CHECK(vkEndCommandBuffer(second));
      submit_and_wait(c, 1, &second);
      vkFreeCommandBuffers(c->dev, c->pool, 1, &second);
   } else {
      submit_and_wait(c, 1, &first);
   }

   struct verdict v = compare_dst(c);

   printf("case=%-22s copies=%u sec=%d barrier=%d read=%s bad=%u "
          "first_got=0x%08x want=0x%08x%s RESULT: %s\n",
          cd->name, cd->copies, cd->copy_in_secondary, cd->barrier,
          cd->read_in_second_submit ? "submit2"
                                    : (cd->read_in_second_cb ? "cb2" : "cb1"),
          v.bad, v.first_got, v.first_want,
          cd->informative_only ? " [info: no implicit order, spec gives no guarantee]" : "",
          v.bad ? "FAIL" : "PASS");

   fails = (v.bad && !cd->informative_only) ? 1 : 0;

   vkFreeCommandBuffers(c->dev, c->pool, 1, &first);
   if (s1)
      vkFreeCommandBuffers(c->dev, c->pool, 1, &s1);
   return fails;
}

int
main(void)
{
   struct ctx c = { 0 };
   c.qf = UINT32_MAX;
   c.device_mem = UINT32_MAX;
   c.host_mem = UINT32_MAX;
   c.w = env_u32("W", 256);
   c.h = env_u32("H", 256);
   uint32_t iters = env_u32("ITERS", 8);
   c.buf_size = (VkDeviceSize) c.w * c.h * 4;

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-b2i-ccu-clean-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   CHECK(vkCreateInstance(
      &(VkInstanceCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
         .pApplicationInfo = &ai,
      },
      NULL, &c.inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(c.inst, &nd, NULL));
   if (!nd)
      return 1;
   VkPhysicalDevice devices[8];
   if (nd > 8)
      nd = 8;
   CHECK(vkEnumeratePhysicalDevices(c.inst, &nd, devices));
   c.pd = devices[0];

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(c.pd, &props);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &nq, NULL);
   VkQueueFamilyProperties queues[16];
   if (nq > 16)
      nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(c.pd, &nq, queues);
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         c.qf = i;
         break;
      }
   }
   if (c.qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = c.qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   CHECK(vkCreateDevice(c.pd,
                        &(VkDeviceCreateInfo) {
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .queueCreateInfoCount = 1,
                           .pQueueCreateInfos = &qci,
                        },
                        NULL, &c.dev));
   vkGetDeviceQueue(c.dev, c.qf, 0, &c.queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c.pd, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if (c.device_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         c.device_mem = i;
      if (c.host_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         c.host_mem = i;
   }
   if (c.device_mem == UINT32_MAX || c.host_mem == UINT32_MAX)
      return 1;

   create_image(&c, VK_FORMAT_B8G8R8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                &c.x, &c.x_mem);

   c.src = create_buffer(&c, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, c.host_mem,
                         &c.src_mem, &c.src_map);
   c.seed = create_buffer(&c, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, c.host_mem,
                          &c.seed_mem, &c.seed_map);
   c.dst = create_buffer(&c, VK_BUFFER_USAGE_TRANSFER_DST_BIT, c.host_mem,
                         &c.dst_mem, &c.dst_map);
   fill_lcg(c.src_map, c.buf_size / 4, SEED_A);
   fill_lcg(c.seed_map, c.buf_size / 4, SEED_B);

   CHECK(vkCreateCommandPool(c.dev,
                             &(VkCommandPoolCreateInfo) {
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = c.qf,
                             },
                             NULL, &c.pool));

   static const struct case_desc cases[] = {
      /* name, copies, copy_in_secondary, barrier, read_in_second_cb,
       * read_in_second_submit, informative_only */
      { "same-cb-barrier", 1, false, true, false, false, false },
      { "same-cb-nobarrier", 1, false, false, false, false, true },
      { "secondary-norp", 1, true, true, false, false, false },
      { "two-cb-one-submit", 1, false, true, true, false, true },
      { "two-submit-nobarrier", 1, false, false, false, true, false },
      { "four-copies-barrier", 4, false, true, false, false, false },
   };

   printf("device: %s (chip_id 0x%08x)\n", props.deviceName, props.deviceID);
   printf("image=%ux%u, iters=%u; seed=0x%08x copied=0x%08x; a stale read shows the "
          "seed pattern, 0x5a5a5a5a would mean the read never ran\n",
          c.w, c.h, iters, ((uint32_t *) c.seed_map)[0],
          ((uint32_t *) c.src_map)[0]);

   int fails = 0;
   for (uint32_t it = 0; it < iters; it++) {
      for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
         fails += run_case(&c, &cases[i]);
   }
   printf("RESULT: %s (%d failing verdict case-runs of %u)\n",
          fails ? "FAIL" : "PASS", fails,
          iters * (int) (sizeof(cases) / sizeof(cases[0])));

   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyBuffer(c.dev, c.src, NULL);
   vkDestroyBuffer(c.dev, c.seed, NULL);
   vkDestroyBuffer(c.dev, c.dst, NULL);
   vkFreeMemory(c.dev, c.src_mem, NULL);
   vkFreeMemory(c.dev, c.seed_mem, NULL);
   vkFreeMemory(c.dev, c.dst_mem, NULL);
   vkDestroyImage(c.dev, c.x, NULL);
   vkFreeMemory(c.dev, c.x_mem, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   return fails ? 1 : 0;
}
