/*
 * Does a CCU clean marked by buffer->image survive a command buffer that ends inside a pass?
 *
 * WHY THIS EXISTS
 *
 * 0013 fixes a real A7XX hole: CP_BLIT writes land in the CCU and a later blit reader in the same
 * submit reads memory as it was before the copy.  Its form is deliberately lazy -
 *
 *    cmd->state.cache.flush_bits |= TU_CMD_FLAG_CCU_CLEAN_COLOR | TU_CMD_FLAG_WAIT_FOR_IDLE;
 *
 * at the tail of tu_copy_buffer_to_image() - so that the next natural flush point pays for a whole
 * group of copies at once.  Its own header names the assumption: "a command buffer that ends here
 * merges into the CCU clean that tu_EndCommandBuffer() already emits".
 *
 * That merge does not happen for every command buffer.  tu_EndCommandBuffer() (tu_cmd_buffer.cc
 * :5624-5642) does it only when
 *
 *    !cmd_buffer->state.pass || suspend_resume == SR_IN_CHAIN ||
 *    suspend_resume == SR_IN_CHAIN_AFTER_PRE_CHAIN
 *
 * and a secondary begun with VkCommandBufferInheritanceInfo::renderPass has state.pass set
 * (tu_cmd_buffer.cc:4760) with suspend_resume SR_NONE, so the second block is skipped.  0013 also
 * marks `state.cache`, while a command buffer recorded inside a pass routes its blits through
 * `state.renderpass_cache` (tu_clear_blit.cc:783, :1935), and tu_CmdExecuteCommands() re-inits the
 * primary's cache without reading the secondary's (:6902-6910).  So the marked clean is neither
 * emitted nor carried.  The safety review recorded this as a verified finding on 2026-12-07; this
 * probe says what it is worth.
 *
 * WHAT IT RUNS
 *
 * Image X (B8G8R8A8_UNORM, VK_IMAGE_LAYOUT_GENERAL throughout, not a pass attachment) and a colour
 * attachment image for a one-attachment LOAD/STORE render pass.  Every buffer holds a deterministic
 * LCG pattern; X is first seeded with a *different* LCG pattern, so a stale read returns something
 * recognisable instead of coincidentally matching or reading as zeros.  Four arms:
 *
 *   inline-control        the copy and the read both recorded in the primary, outside any pass.
 *                         0013's own gate (tests/rp6-vkd3d-sparse-test.c, 94 checks) covers this;
 *                         it is here so the other three are read against a working baseline.
 *   secondary-copy        the copy recorded in a secondary that has no render pass in its
 *                         inheritance info, executed outside a pass: state.pass is NULL, so the
 *                         clean is emitted at its EndCommandBuffer.  Isolates "is a secondary"
 *                         from "is state.pass set".
 *   pass-continue-copy    the copy recorded in a secondary with the pass named in its inheritance
 *                         info and executed inside that pass; state.pass is set, so the clean is
 *                         dropped.  The read is recorded in the primary after vkCmdEndRenderPass
 *                         with a normal outside-the-pass barrier, which makes the whole shape
 *                         legal: this is the arm whose result is a verdict.
 *   in-pass-read          copy in S1, read in S2, both inside the pass, no dependency between them
 *                         (a pipeline barrier with a TRANSFER source stage is not allowed inside a
 *                         subpass, so no legal dependency exists in this shape).  Informational
 *                         only: the application is on its own here.
 *
 * The comparison is the whole image.  `bad=N` of W*H words, with the first observed value printed:
 * the seed pattern's first word is 0x%08x, so a stale read is visible as that value.
 *
 * HOW TO READ THE RESULT
 *
 * pass-continue-copy is the arm that must pass.  If it fails on the release line and
 * inline-control passes, 0013's lazy form is wrong for command buffers that end inside a pass and
 * the marked clean has to become an emitted one there (or be marked in the cache the blit path
 * actually uses).  If every arm passes, the drop is harmless in the shapes an application can
 * legally record - a store flush at the end of the pass covers it - and the finding is a
 * latent-defect note rather than a shipped bug.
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
   VkImage x, x_attach;
   VkDeviceMemory x_mem, x_attach_mem;
   VkImageView x_attach_view;
   VkRenderPass rp;
   VkFramebuffer fb;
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
                             .sType =
                                VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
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
                             .sType =
                                VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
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

static void
begin_secondary(struct ctx *c, VkCommandBuffer cb, bool with_render_pass)
{
   VkCommandBufferInheritanceInfo inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = with_render_pass ? c->rp : VK_NULL_HANDLE,
      .subpass = 0,
   };
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo) {
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                 .flags = with_render_pass
                                 ? VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT
                                 : 0,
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

/* A legal dependency between the copy and the read, recorded outside a pass. */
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
begin_pass(struct ctx *c, VkCommandBuffer cb, bool secondary_contents)
{
   vkCmdBeginRenderPass(cb,
                        &(VkRenderPassBeginInfo) {
                           .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                           .renderPass = c->rp,
                           .framebuffer = c->fb,
                           .renderArea = { { 0, 0 }, { c->w, c->h } },
                        },
                        secondary_contents
                           ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS
                           : VK_SUBPASS_CONTENTS_INLINE);
}

struct case_desc {
   const char *name;
   bool copy_in_secondary;
   bool with_render_pass; /* inheritance info names the pass: state.pass is set */
   bool read_in_secondary;
   bool barrier;
   bool informative_only;
};

static int
run_case(struct ctx *c, const struct case_desc *cd)
{
   /* Fresh seed every case: X starts at pattern B, the copy carries pattern A. */
   VkCommandBuffer seed_cb = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   CHECK(vkBeginCommandBuffer(seed_cb,
                              &(VkCommandBufferBeginInfo) {
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                              }));
   vkCmdPipelineBarrier(seed_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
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
   record_copy_b2i(c, seed_cb, c->seed);
   CHECK(vkEndCommandBuffer(seed_cb));

   VkCommandBuffer s1 = VK_NULL_HANDLE, s2 = VK_NULL_HANDLE;
   if (cd->copy_in_secondary) {
      s1 = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
      begin_secondary(c, s1, cd->with_render_pass);
      record_copy_b2i(c, s1, c->src);
      CHECK(vkEndCommandBuffer(s1));
   }
   if (cd->read_in_secondary) {
      s2 = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
      begin_secondary(c, s2, cd->with_render_pass);
      record_copy_i2b(c, s2, c->dst);
      CHECK(vkEndCommandBuffer(s2));
   }

   VkCommandBuffer primary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   CHECK(vkBeginCommandBuffer(primary,
                              &(VkCommandBufferBeginInfo) {
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                              }));

   if (cd->with_render_pass) {
      /* The attachment image only has to exist for the pass; nothing is drawn,
       * so the pass contributes its own store flushes and nothing else.
       */
      begin_pass(c, primary, true);
      if (cd->copy_in_secondary)
         vkCmdExecuteCommands(primary, 1, &s1);
      if (cd->read_in_secondary)
         vkCmdExecuteCommands(primary, 1, &s2);
      vkCmdEndRenderPass(primary);
      if (!cd->read_in_secondary) {
         record_barrier(c, primary);
         record_copy_i2b(c, primary, c->dst);
      }
   } else if (cd->copy_in_secondary) {
      vkCmdExecuteCommands(primary, 1, &s1);
      if (cd->barrier)
         record_barrier(c, primary);
      record_copy_i2b(c, primary, c->dst);
   } else {
      record_copy_b2i(c, primary, c->src);
      if (cd->barrier)
         record_barrier(c, primary);
      record_copy_i2b(c, primary, c->dst);
   }
   CHECK(vkEndCommandBuffer(primary));

   const VkCommandBuffer cbs[] = { seed_cb, primary };
   CHECK(vkQueueSubmit(c->queue, 2,
                       &(VkSubmitInfo) {
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 2,
                          .pCommandBuffers = cbs,
                       },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));

   const uint32_t *got = c->dst_map;
   const uint32_t *want = c->src_map;
   size_t words = c->buf_size / 4;
   uint32_t bad = 0, first_got = 0, first_want = 0;
   for (size_t i = 0; i < words; i++) {
      if (got[i] == want[i])
         continue;
      if (!bad) {
         first_got = got[i];
         first_want = want[i];
      }
      bad++;
   }

   printf("case=%-22s sec=%d inherit_rp=%d read_in_sec=%d barrier=%d bad=%u "
          "first_got=0x%08x want=0x%08x%s RESULT: %s\n",
          cd->name, cd->copy_in_secondary, cd->with_render_pass,
          cd->read_in_secondary, cd->barrier, bad, first_got, first_want,
          cd->informative_only ? " [informational]" : "",
          (bad && !cd->informative_only) ? "FAIL" : "PASS");

   vkFreeCommandBuffers(c->dev, c->pool, 1, &seed_cb);
   vkFreeCommandBuffers(c->dev, c->pool, 1, &primary);
   if (s1)
      vkFreeCommandBuffers(c->dev, c->pool, 1, &s1);
   if (s2)
      vkFreeCommandBuffers(c->dev, c->pool, 1, &s2);
   return (bad && !cd->informative_only) ? 1 : 0;
}

int
main(void)
{
   struct ctx c = { 0 };
   c.w = env_u32("W", 256);
   c.h = env_u32("H", 256);
   uint32_t iters = env_u32("ITERS", 8);
   c.buf_size = (VkDeviceSize) c.w * c.h * 4;

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-pass-continue-clean-probe",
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
   create_image(&c, VK_FORMAT_B8G8R8A8_UNORM,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &c.x_attach,
                &c.x_attach_mem);
   CHECK(vkCreateImageView(c.dev,
                           &(VkImageViewCreateInfo) {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = c.x_attach,
                              .viewType = VK_IMAGE_VIEW_TYPE_2D,
                              .format = VK_FORMAT_B8G8R8A8_UNORM,
                              .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                                    1, 0, 1 },
                           },
                           NULL, &c.x_attach_view));

   CHECK(vkCreateRenderPass(c.dev,
                            &(VkRenderPassCreateInfo) {
                               .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                               .attachmentCount = 1,
                               .pAttachments =
                                  &(VkAttachmentDescription) {
                                     .format = VK_FORMAT_B8G8R8A8_UNORM,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                     .initialLayout =
                                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     .finalLayout =
                                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                  },
                               .subpassCount = 1,
                               .pSubpasses =
                                  &(VkSubpassDescription) {
                                     .pipelineBindPoint =
                                        VK_PIPELINE_BIND_POINT_GRAPHICS,
                                     .colorAttachmentCount = 1,
                                     .pColorAttachments =
                                        &(VkAttachmentReference) {
                                           0,
                                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        },
                                  },
                            },
                            NULL, &c.rp));
   CHECK(vkCreateFramebuffer(c.dev,
                             &(VkFramebufferCreateInfo) {
                                .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                .renderPass = c.rp,
                                .attachmentCount = 1,
                                .pAttachments = &c.x_attach_view,
                                .width = c.w,
                                .height = c.h,
                                .layers = 1,
                             },
                             NULL, &c.fb));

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
      { "inline-control", false, false, false, true, false },
      { "secondary-no-rp", true, false, false, true, false },
      { "pass-continue-copy", true, true, false, false, false },
      { "in-pass-read", true, true, true, false, true },
   };

   printf("device: %s (chip_id 0x%08x)\n", props.deviceName, props.deviceID);
   printf("image=%ux%u, iters=%u; seed=0x%08x copied=0x%08x; a stale read shows "
          "the seed pattern\n",
          c.w, c.h, iters, ((uint32_t *) c.seed_map)[0],
          ((uint32_t *) c.src_map)[0]);

   int fails = 0;
   for (uint32_t it = 0; it < iters; it++) {
      for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
         fails += run_case(&c, &cases[i]);
   }
   printf("RESULT: %s (%d failing case-runs of %u)\n", fails ? "FAIL" : "PASS",
          fails, iters * (int) (sizeof(cases) / sizeof(cases[0])));

   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyBuffer(c.dev, c.src, NULL);
   vkDestroyBuffer(c.dev, c.seed, NULL);
   vkDestroyBuffer(c.dev, c.dst, NULL);
   vkFreeMemory(c.dev, c.src_mem, NULL);
   vkFreeMemory(c.dev, c.seed_mem, NULL);
   vkFreeMemory(c.dev, c.dst_mem, NULL);
   vkDestroyFramebuffer(c.dev, c.fb, NULL);
   vkDestroyRenderPass(c.dev, c.rp, NULL);
   vkDestroyImageView(c.dev, c.x_attach_view, NULL);
   vkDestroyImage(c.dev, c.x, NULL);
   vkDestroyImage(c.dev, c.x_attach, NULL);
   vkFreeMemory(c.dev, c.x_mem, NULL);
   vkFreeMemory(c.dev, c.x_attach_mem, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   return fails ? 1 : 0;
}
