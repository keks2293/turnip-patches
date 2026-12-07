/*
 * Does vkCmdClearAttachments take the route its render pass decided for it?
 *
 * WHY THIS EXISTS
 *
 * 0008 gives A740 the generic clear (has_generic_clear in the device table) and gates it per
 * render pass: a pass that LOADS an attachment must clear the old way, because the generic
 * colour clear loses the bottom band of a 1024x1024 colour image on this hardware exactly when
 * the same pass resolves a load (results/lrz-stale-clear-probe.log; the gate is
 * tu_render_pass_cond_config(), tu_pass.cc:585-602, and tests/a740-lrz-tile-probe.c
 * one-load-nodraw / clear-load-load are its regression cases).
 *
 * The decision lives in `pass->generic_clear` and four sites read it back, one of them being
 * in-pass vkCmdClearAttachments (tu_clear_blit.cc:6193).  Two of those reads cannot see a
 * decision at all:
 *
 *   - `tu_setup_dynamic_inheritance()` (tu_pass.cc:1926) builds a secondary's
 *     `cmd->dynamic_pass` field by field and never assigns generic_clear, so a secondary
 *     recorded with VkCommandBufferInheritanceRenderingInfo reads a zeroed field.  It always
 *     takes the non-generic route, whatever the pass it is executed inside decided.  Verified by
 *     reading: generic_clear is assigned only in tu_render_pass_cond_config(), which is called
 *     from the two render-pass creation paths (tu_pass.cc:1407, :1919).
 *   - the dynamic_pass route is also what vkCmdBeginRendering sets for a *primary*
 *     (tu_cmd_buffer.cc:7494), so the same zero applies outside secondaries.
 *
 * And the geometry the gate was validated with is whole-attachment clears at pass begin, not a
 * vkCmdClearAttachments with a partial rectangle.  The hardware defect that made the gate
 * necessary is a *band* whose height depends on the scissor (rp_load_load_noscissor vs
 * rp_load_load in tests/a740-lrz-tile-probe.c), so a partial rect is a shape worth pricing even
 * for the inline case.
 *
 * WHAT IT RENDERS
 *
 * One 1024x1024 B8G8R8A8_UNORM image and one D32_SFLOAT depth image.  Each case seeds the
 * colour to black, then runs one render pass whose colour attachment is cleared to black and
 * stored, and calls vkCmdClearAttachments over it with white.  Nothing is drawn: the only
 * operations are the pass clear, the attachment clear, and the store, so whatever lands in
 * memory is exactly what the clear path wrote.
 *
 * Three binary variables give the matrix:
 *
 *   route    : the clear recorded inline in the primary, or recorded in a secondary executed
 *              inside the pass.  The secondary is what the finding is about: its generic_clear
 *              is read as false, so the two routes must agree in the pixels they produce.
 *   gate     : the pass clears everything (generic_clear true) or loads depth (false).  The
 *              route differs between these two arms, so each appears twice.
 *   geometry : a full-extent rectangle, or a 96-row band along the bottom - a multiple of
 *              gmem_align_h (32) that includes the 48-row band height the gate was written for.
 *
 * Then the image is copied to a host-visible buffer and every pixel compared.  Colour values are
 * restricted to the components 0.0 and 1.0 so the UNORM8 round trip is exact in both directions
 * and a mismatch can only mean the wrong thing landed, not a conversion.
 *
 * HOW TO READ THE RESULT
 *
 * Every case must print bad=0.  A secondary arm that fails where its inline twin passes is the
 * finding with teeth: the missing generic_clear is then load-bearing, not merely a lost
 * optimisation.  An arm that fails where its gate twin passes - band or no band - is a hole in
 * the gate itself rather than in the inheritance.  Run it on the unpatched driver first: a probe
 * that already fails there validates nothing (see tests/a740-tile-resolve-probe.c, "HOW TO USE IT
 * AS A GATE").
 *
 * Env: W, H, ITERS (iterations per case, default 8 - a race that fires once is still caught),
 * MODE (TU_AUTOTUNE_ALGO, only echoed; run the probe once per forced mode, because a pass that
 * the autotuner puts in SYSMEM does not use the GMEM clear path at all).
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

struct ctx {
   VkInstance inst;
   VkPhysicalDevice pd;
   VkDevice dev;
   VkQueue queue;
   uint32_t qf;
   uint32_t host_mem;
   uint32_t device_mem;
   VkCommandPool pool;
   uint32_t w;
   uint32_t h;
   VkImage color;
   VkDeviceMemory color_mem;
   VkImageView color_view;
   VkImage depth;
   VkDeviceMemory depth_mem;
   VkImageView depth_view;
   VkBuffer readback;
   VkDeviceMemory readback_mem;
   void *map;
};

static uint32_t
env_u32(const char *name, uint32_t dflt)
{
   const char *v = getenv(name);
   return v && *v ? (uint32_t) strtoul(v, NULL, 0) : dflt;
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
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = c->device_mem,
   };
   CHECK(vkAllocateMemory(c->dev, &ai, NULL, mem));
   CHECK(vkBindImageMemory(c->dev, *image, *mem, 0));
}

static VkImageView
create_view(struct ctx *c, VkImage image, VkFormat format,
            VkImageAspectFlags aspect)
{
   VkImageViewCreateInfo vci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = format,
      .subresourceRange = { aspect, 0, 1, 0, 1 },
   };
   VkImageView view;
   CHECK(vkCreateImageView(c->dev, &vci, NULL, &view));
   return view;
}

static void
transition(struct ctx *c, VkCommandBuffer cb, VkImage image,
           VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to)
{
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                           VK_ACCESS_MEMORY_WRITE_BIT,
                           .oldLayout = from,
                           .newLayout = to,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = { aspect, 0, 1, 0, 1 },
                        });
}

static VkCommandBuffer
alloc_cb(struct ctx *c, VkCommandBufferLevel level)
{
   VkCommandBufferAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->pool,
      .level = level,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(c->dev, &ai, &cb));
   return cb;
}

static void
begin(struct ctx *c, VkCommandBuffer cb)
{
   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
}

/* One case: seed, one render pass with one vkCmdClearAttachments, readback. */
struct case_desc {
   const char *name;
   bool secondary;   /* record the attachment clear in a secondary command buffer */
   bool depth_load;  /* false: the pass clears everything; true: it loads depth */
   bool band;        /* false: full extent; true: the bottom 96 rows */
};

/* Exact in UNORM8 both ways: components are 0.0 or 1.0.  The words are the image's byte order
 * read little-endian, so B8G8R8A8 puts A in the top byte: black (0,0,0,1) is 0xff000000. */
static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
static const uint32_t black_rgba = 0xff000000u; /* B,G,R,A = 00,00,00,ff */
static const uint32_t white_rgba = 0xffffffffu;

/* The clear the pass under test carries, in the geometry the case asks for. */
static void
emit_clear_attachments(VkCommandBuffer cb, uint32_t w, uint32_t y,
                       uint32_t rows)
{
   VkClearAttachment att = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .colorAttachment = 0,
      .clearValue = { .color = { .float32 =
                    { white[0], white[1], white[2], white[3] } } },
   };
   VkClearRect rect = {
      .rect = { { 0, (int32_t) y }, { w, rows } },
      .baseArrayLayer = 0,
      .layerCount = 1,
   };
   vkCmdClearAttachments(cb, 1, &att, 1, &rect);
}

static int
run_case(struct ctx *c, const struct case_desc *cd)
{
   const uint32_t band_h = 96;
   const uint32_t band_y = c->h - band_h;

   VkCommandBuffer primary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);

   begin(c, primary);

   /* Seed: the colour starts black from a pass that clears and stores it.  With
    * no draws and no loads anywhere, this pass is generic_clear-eligible, which
    * is the shape 0008's header calls correct (two-clear-nodraw).
    */
   transition(c, primary, c->color, VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   transition(c, primary, c->depth, VK_IMAGE_ASPECT_DEPTH_BIT,
              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);

   VkRenderingAttachmentInfo color_att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = c->color_view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue = { .color = { .float32 = { black[0], black[1], black[2],
                                              black[3] } } },
   };
   VkRenderingAttachmentInfo depth_att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = c->depth_view,
      .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue = { .depthStencil = { .depth = 1.0f, .stencil = 0 } },
   };
   VkRenderingInfo seed = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = { { 0, 0 }, { c->w, c->h } },
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_att,
      .pDepthAttachment = &depth_att,
   };
   vkCmdBeginRendering(primary, &seed);
   vkCmdEndRendering(primary);

   /* The pass under test.  Its colour attachment is cleared (so
    * att->clear_mask is set and the store path sees a clear value to pair with
    * it) and stored; depth either clears with it or loads, which is what flips
    * pass->generic_clear.
    */
   VkRenderingAttachmentInfo test_color = color_att;
   VkRenderingAttachmentInfo test_depth = depth_att;
   test_depth.loadOp =
      cd->depth_load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;

   VkRenderingInfo body = seed;
   body.pColorAttachments = &test_color;
   body.pDepthAttachment = &test_depth;
   body.flags =
      cd->secondary ? VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT : 0;

   VkCommandBuffer secondary = VK_NULL_HANDLE;
   if (cd->secondary) {
      secondary = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_SECONDARY);      VkFormat formats[1] = { VK_FORMAT_B8G8R8A8_UNORM };
      VkCommandBufferInheritanceRenderingInfo inherit_rendering = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO,
         .colorAttachmentCount = 1,
         .pColorAttachmentFormats = formats,
         .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
      };
      VkCommandBufferInheritanceInfo inherit = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
         .pNext = &inherit_rendering,
      };
      CHECK(vkBeginCommandBuffer(secondary, &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,
         .pInheritanceInfo = &inherit,
      }));
   }

   vkCmdBeginRendering(primary, &body);
   if (cd->secondary) {
      /* Recorded in the secondary: this is the call whose route the probe asks
       * about.  Its generic_clear reads false whatever the pass says, so it
       * takes the cp_blit route even in a pass the gate allowed the generic
       * clear in.
       */
      emit_clear_attachments(secondary, c->w, cd->band ? band_y : 0,
                             cd->band ? band_h : c->h);
      CHECK(vkEndCommandBuffer(secondary));
      vkCmdExecuteCommands(primary, 1, &secondary);
   } else {
      emit_clear_attachments(primary, c->w, cd->band ? band_y : 0,
                             cd->band ? band_h : c->h);
   }
   vkCmdEndRendering(primary);

   transition(c, primary, c->color, VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vkCmdCopyImageToBuffer(primary, c->color,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c->readback, 1,
                          &(VkBufferImageCopy) {
                             .bufferRowLength = c->w,
                             .bufferImageHeight = c->h,
                             .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                                   0, 1 },
                             .imageExtent = { c->w, c->h, 1 },
                          });
   CHECK(vkEndCommandBuffer(primary));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &primary,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));

   /* Compare, and report the first mismatch and how far the wrong rows reach: a
    * band defect shows as a contiguous run at the bottom, a route defect as
    * everything.
    */
   const uint32_t *px = c->map;
   uint32_t bad = 0, first_bad = 0;
   uint32_t first_bad_row = 0xffffffffu, last_bad_row = 0;
   for (uint32_t y = 0; y < c->h; y++) {
      for (uint32_t x = 0; x < c->w; x++) {
         uint32_t want = (!cd->band || y >= band_y) ? white_rgba : black_rgba;
         uint32_t got = px[y * c->w + x];
         if (got == want)
            continue;
         if (!bad)
            first_bad = got;
         bad++;
         if (y < first_bad_row)
            first_bad_row = y;
         if (y > last_bad_row)
            last_bad_row = y;
      }
   }

   char rows[32];
   if (bad)
      snprintf(rows, sizeof rows, "%u..%u", first_bad_row, last_bad_row);
   else
      snprintf(rows, sizeof rows, "n/a");

   printf("case=%-28s sec=%d gate_loads=%d band=%d bad=%u first_observed=0x%08x "
          "rows=%s RESULT: %s\n",
          cd->name, cd->secondary, cd->depth_load, cd->band, bad, first_bad,
          rows, bad ? "FAIL" : "PASS");

   /* Put the colour back where the next case expects it (attachment layout). */
   VkCommandBuffer fix = alloc_cb(c, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
   begin(c, fix);
   transition(c, fix, c->color, VK_IMAGE_ASPECT_COLOR_BIT,
              VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   CHECK(vkEndCommandBuffer(fix));
   si.pCommandBuffers = &fix;
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));

   vkFreeCommandBuffers(c->dev, c->pool, 1, &primary);
   vkFreeCommandBuffers(c->dev, c->pool, 1, &fix);
   if (secondary)
      vkFreeCommandBuffers(c->dev, c->pool, 1, &secondary);

   return bad ? 1 : 0;
}

int
main(void)
{
   struct ctx c = { 0 };
   c.w = env_u32("W", 1024);
   c.h = env_u32("H", 1024);
   uint32_t iters = env_u32("ITERS", 8);

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-clear-attach-route-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkPhysicalDeviceVulkan13Features f13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .dynamicRendering = VK_TRUE,
      .synchronization2 = VK_TRUE,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   CHECK(vkCreateInstance(&ici, NULL, &c.inst));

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
   c.qf = UINT32_MAX;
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
   f13.pNext = NULL;
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &f13,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(c.pd, &dci, NULL, &c.dev));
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
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                &c.color, &c.color_mem);
   c.color_view = create_view(&c, c.color, VK_FORMAT_B8G8R8A8_UNORM,
                              VK_IMAGE_ASPECT_COLOR_BIT);
   create_image(&c, VK_FORMAT_D32_SFLOAT,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &c.depth,
                &c.depth_mem);
   c.depth_view = create_view(&c, c.depth, VK_FORMAT_D32_SFLOAT,
                              VK_IMAGE_ASPECT_DEPTH_BIT);

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = (VkDeviceSize) c.w * c.h * 4,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   CHECK(vkCreateBuffer(c.dev, &bci, NULL, &c.readback));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(c.dev, c.readback, &req);
   VkMemoryAllocateInfo bai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = c.host_mem,
   };
   CHECK(vkAllocateMemory(c.dev, &bai, NULL, &c.readback_mem));
   CHECK(vkBindBufferMemory(c.dev, c.readback, c.readback_mem, 0));
   CHECK(vkMapMemory(c.dev, c.readback_mem, 0, VK_WHOLE_SIZE, 0, &c.map));

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = c.qf,
   };
   CHECK(vkCreateCommandPool(c.dev, &pci, NULL, &c.pool));

   static const struct case_desc cases[] = {
      { "inline-full-noload", false, false, false },
      { "inline-full-loads", false, true, false },
      { "inline-band-noload", false, false, true },
      { "inline-band-loads", false, true, true },
      { "secondary-full-noload", true, false, false },
      { "secondary-full-loads", true, true, false },
      { "secondary-band-noload", true, false, true },
      { "secondary-band-loads", true, true, true },
   };

   printf("device: %s (chip_id 0x%08x)\n", props.deviceName, props.deviceID);
   printf("image=%ux%u B8G8R8A8_UNORM + D32_SFLOAT, iters=%u, mode=%s\n", c.w,
          c.h, iters, getenv("TU_AUTOTUNE_ALGO") ? getenv("TU_AUTOTUNE_ALGO")
                                                 : "default");
   printf("expect: %s where the rect is, %s everywhere else; a secondary arm "
          "that differs from its inline twin is the finding\n",
          "0xffffffff", "0xff000000");

   int fails = 0;
   for (uint32_t it = 0; it < iters; it++) {
      for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
         fails += run_case(&c, &cases[i]);
   }

   printf("RESULT: %s (%d failing case-runs of %u)\n", fails ? "FAIL" : "PASS",
          fails, iters * (int) (sizeof(cases) / sizeof(cases[0])));

   vkUnmapMemory(c.dev, c.readback_mem);
   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyBuffer(c.dev, c.readback, NULL);
   vkFreeMemory(c.dev, c.readback_mem, NULL);
   vkDestroyImageView(c.dev, c.color_view, NULL);
   vkDestroyImage(c.dev, c.color, NULL);
   vkFreeMemory(c.dev, c.color_mem, NULL);
   vkDestroyImageView(c.dev, c.depth_view, NULL);
   vkDestroyImage(c.dev, c.depth, NULL);
   vkFreeMemory(c.dev, c.depth_mem, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   return fails ? 1 : 0;
}
