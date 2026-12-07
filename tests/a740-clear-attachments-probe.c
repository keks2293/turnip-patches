/*
 * A narrow vkCmdClearAttachments() probe for the GMEM clear path.
 *
 * The interesting shape is several clear rectangles with several attachments:
 * tu_clear_gmem_attachments() used to walk rect -> attachment, and the 0019
 * candidate walks attachment -> rect.  This probe checks that both the cleared
 * rectangles and the untouched pixels are still exact.
 *
 * Two cases:
 *   1. two RGBA8 color attachments, three non-overlapping rects
 *   2. three-layer RGBA8 array image, multiview render pass, two rects
 *   3. D32_SFLOAT_S8_UINT depth+stencil, two rects
 *
 * The color cases use loadOp=LOAD so the original pattern is visible outside
 * the clear rectangles.  The depth case starts with a known clear value and
 * likewise clears only two rects.  Any wrong rectangle or stale register
 * state shows up as a mismatch in the readback.
 *
 * Every readback here is preceded by barrier_pass_to_copy(): a render pass instance ends with
 * an implicit dependency that orders its own layout transition, and that is not visibility for
 * a later TRANSFER read of the attachment.  Without it the readback raced the pass and the
 * d32s8 case reported a partial depth clear on the ship line and on the unpatched baseline
 * alike; with it the case is exact.  See results/d32s8-attach-clear-probe.log for the paired
 * measurement and tests/a740-d32s8-attach-clear-probe.c for the instrument that isolated it.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 512
#define H 512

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
   uint32_t queue_family;
   uint32_t host_mem;
   uint32_t device_mem;
   VkCommandPool pool;
   VkCommandBuffer cb;
};

static void
init_ctx(struct ctx *c)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-clear-attachments-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   CHECK(vkCreateInstance(&ici, NULL, &c->inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(c->inst, &nd, NULL));
   if (!nd) {
      fprintf(stderr, "no Vulkan device\n");
      exit(1);
   }
   VkPhysicalDevice *devices = malloc(nd * sizeof(*devices));
   CHECK(vkEnumeratePhysicalDevices(c->inst, &nd, devices));
   c->pd = devices[0];
   free(devices);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(c->pd, &props);
   printf("device: %s (vendor 0x%04x, chip_id 0x%08x)\n", props.deviceName,
          props.vendorID, props.deviceID);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, NULL);
   VkQueueFamilyProperties *queues = malloc(nq * sizeof(*queues));
   vkGetPhysicalDeviceQueueFamilyProperties(c->pd, &nq, queues);
   c->queue_family = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         c->queue_family = i;
         break;
      }
   }
   free(queues);
   if (c->queue_family == UINT32_MAX) {
      fprintf(stderr, "no graphics queue\n");
      exit(1);
   }

   VkPhysicalDeviceVulkan11Features v11 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
      .multiview = VK_TRUE,
   };
   VkPhysicalDeviceFeatures2 features2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &v11,
   };
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = c->queue_family,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &features2,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(c->pd, &dci, NULL, &c->dev));
   vkGetDeviceQueue(c->dev, c->queue_family, 0, &c->queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(c->pd, &mp);
   c->host_mem = UINT32_MAX;
   c->device_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if (c->host_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         c->host_mem = i;
      if (c->device_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         c->device_mem = i;
   }
   if (c->host_mem == UINT32_MAX || c->device_mem == UINT32_MAX) {
      fprintf(stderr, "no suitable memory types\n");
      exit(1);
   }

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = c->queue_family,
   };
   CHECK(vkCreateCommandPool(c->dev, &pci, NULL, &c->pool));
   VkCommandBufferAllocateInfo ai_cb = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = c->pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(c->dev, &ai_cb, &c->cb));
}

static VkDeviceMemory
alloc_memory(struct ctx *c, VkDeviceSize size, uint32_t type)
{
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = type,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(c->dev, &ai, NULL, &mem));
   return mem;
}

static VkBuffer
create_buffer(struct ctx *c, VkDeviceSize size, VkBufferUsageFlags usage,
              VkDeviceMemory *mem)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf;
   CHECK(vkCreateBuffer(c->dev, &bci, NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(c->dev, buf, &req);
   *mem = alloc_memory(c, req.size, c->host_mem);
   CHECK(vkBindBufferMemory(c->dev, buf, *mem, 0));
   return buf;
}

static VkImage
create_image(struct ctx *c, uint32_t layers, VkDeviceMemory *mem)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(c->dev, &ici, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(c->dev, image, &req);
   *mem = alloc_memory(c, req.size, c->device_mem);
   CHECK(vkBindImageMemory(c->dev, image, *mem, 0));
   return image;
}

static VkImageView
create_view(struct ctx *c, VkImage image, uint32_t layers)
{
   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = layers,
      },
   };
   VkImageView view;
   CHECK(vkCreateImageView(c->dev, &vi, NULL, &view));
   return view;
}

static void
transition(struct ctx *c, VkImage image, uint32_t layers,
           VkImageLayout old_layout, VkImageLayout new_layout)
{
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = layers,
      },
   };
   if (old_layout == VK_IMAGE_LAYOUT_UNDEFINED)
      barrier.srcAccessMask = 0;
   else
      barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT |
                              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   if (new_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   else if (new_layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
      barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                              VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   else
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);
}

static void
submit_and_wait(struct ctx *c)
{
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &c->cb,
   };
   CHECK(vkQueueSubmit(c->queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(c->queue));
}

/* A read outside a render pass instance needs a dependency of its own: the implicit
 * dependency at the end of the instance orders the pass's layout transition, it does
 * not make the attachment writes visible to a later TRANSFER read.  Without this the
 * readback races the pass and the mismatch says nothing about the driver - which is
 * what it did here until this helper was added (see results/d32s8-attach-clear-probe.log
 * for the paired measurement: every shape with the dependency is exact).
 * a740-gmem-store-layers-probe has had the same barrier since it was written.
 */
static void
barrier_pass_to_copy(struct ctx *c, VkImage image, VkImageAspectFlags aspect,
                     uint32_t layer_count, VkAccessFlags src_access)
{
   VkMemoryBarrier mb = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
      .srcAccessMask = src_access,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };
   VkImageMemoryBarrier ib = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = src_access,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = {
         .aspectMask = aspect,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = layer_count,
      },
   };
   vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 1,
                        &ib);
}

static uint32_t
pack_color(float r, float g, float b, float a)
{
   uint32_t rv = (uint32_t) (r * 255.0f + 0.5f);
   uint32_t gv = (uint32_t) (g * 255.0f + 0.5f);
   uint32_t bv = (uint32_t) (b * 255.0f + 0.5f);
   uint32_t av = (uint32_t) (a * 255.0f + 0.5f);
   return rv | (gv << 8) | (bv << 16) | (av << 24);
}

static bool
in_rect(uint32_t x, uint32_t y, const VkClearRect *r)
{
   return x >= (uint32_t) r->rect.offset.x &&
          x < (uint32_t) (r->rect.offset.x + r->rect.extent.width) &&
          y >= (uint32_t) r->rect.offset.y &&
          y < (uint32_t) (r->rect.offset.y + r->rect.extent.height);
}

static int
check_case(const char *name, uint32_t *got, uint32_t pattern, uint32_t clear,
           const VkClearRect *rects, uint32_t rect_count, uint32_t layers)
{
   uint32_t bad = 0, bad_clear = 0, bad_keep = 0;
   for (uint32_t layer = 0; layer < layers; layer++) {
      const uint32_t *image = got + (size_t) layer * W * H;
      for (uint32_t y = 0; y < H; y++) {
         for (uint32_t x = 0; x < W; x++) {
            bool cleared = false;
            for (uint32_t i = 0; i < rect_count; i++)
               cleared |= in_rect(x, y, &rects[i]);
            uint32_t expected = cleared ? clear : pattern;
            uint32_t actual = image[y * W + x];
            if (actual != expected) {
               bad++;
               if (cleared)
                  bad_clear++;
               else
                  bad_keep++;
               if (bad <= 3)
                  printf("  first mismatch layer=%u x=%u y=%u got=0x%08x expected=0x%08x\n",
                         layer, x, y, actual, expected);
            }
         }
      }
   }
   printf("%s: bad=%u (inside=%u outside=%u) => %s\n", name, bad, bad_clear,
          bad_keep, bad == 0 ? "PASS" : "FAIL");
   return bad != 0;
}

static int
test_two_attachments(struct ctx *c)
{
   const uint32_t layer_count = 1;
   const VkDeviceSize bytes = (VkDeviceSize) W * H * 4;
   VkDeviceMemory image_mems[2], staging_mem, readback_mem;
   VkImage images[2];
   VkImageView views[2];
   VkBuffer staging, readback;
   void *staging_ptr, *readback_ptr;
   int failures = 0;

   for (uint32_t i = 0; i < 2; i++) {
      images[i] = create_image(c, layer_count, &image_mems[i]);
      views[i] = create_view(c, images[i], layer_count);
   }
   staging = create_buffer(c, bytes * 2, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           &staging_mem);
   readback = create_buffer(c, bytes * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            &readback_mem);
   CHECK(vkMapMemory(c->dev, staging_mem, 0, VK_WHOLE_SIZE, 0, &staging_ptr));
   CHECK(vkMapMemory(c->dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &readback_ptr));
   memset(staging_ptr, 0, (size_t) bytes * 2);

   VkAttachmentDescription atts[2] = {
      { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
      { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
   };
   VkAttachmentReference refs[2] = {
      { .attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
      { .attachment = 1, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 2,
      .pColorAttachments = refs,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 2,
      .pAttachments = atts,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &rp));

   VkFramebufferCreateInfo fci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = W,
      .height = H,
      .layers = layer_count,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(c->dev, &fci, NULL, &fb));

   VkClearRect rects[3] = {
      { .rect = { { 0, 0 }, { 128, 128 } }, .baseArrayLayer = 0, .layerCount = 1 },
      { .rect = { { 256, 64 }, { 64, 192 } }, .baseArrayLayer = 0, .layerCount = 1 },
      { .rect = { { 32, 400 }, { 200, 64 } }, .baseArrayLayer = 0, .layerCount = 1 },
   };
   VkClearAttachment clears[2] = {
      { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0,
        .clearValue = { .color = { .float32 = { 1.f, 0.f, 0.f, 1.f } } } },
      { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 1,
        .clearValue = { .color = { .float32 = { 0.f, 1.f, 0.f, 1.f } } } },
   };

   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));

   for (uint32_t i = 0; i < 2; i++)
      transition(c, images[i], layer_count, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   for (uint32_t i = 0; i < 2; i++) {
      uint32_t pattern = i == 0 ? 0x11223344u : 0x55667788u;
      uint32_t *p = (uint32_t *) staging_ptr + i * W * H;
      for (uint32_t k = 0; k < W * H; k++)
         p[k] = pattern;
      VkBufferImageCopy copy = {
         .bufferOffset = i * bytes,
         .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                               .baseArrayLayer = 0, .layerCount = layer_count },
         .imageExtent = { W, H, 1 },
      };
      vkCmdCopyBufferToImage(c->cb, staging, images[i],
                             VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   }
   for (uint32_t i = 0; i < 2; i++)
      transition(c, images[i], layer_count, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = { { 0, 0 }, { W, H } },
   };
   vkCmdBeginRenderPass(c->cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdClearAttachments(c->cb, 2, clears, 3, rects);
   vkCmdEndRenderPass(c->cb);

   for (uint32_t i = 0; i < 2; i++)
      barrier_pass_to_copy(c, images[i], VK_IMAGE_ASPECT_COLOR_BIT, layer_count,
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

   for (uint32_t i = 0; i < 2; i++) {
      VkBufferImageCopy copy = {
         .bufferOffset = i * bytes,
         .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                               .baseArrayLayer = 0, .layerCount = layer_count },
         .imageExtent = { W, H, 1 },
      };
      vkCmdCopyImageToBuffer(c->cb, images[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback, 1, &copy);
   }
   CHECK(vkEndCommandBuffer(c->cb));
   submit_and_wait(c);

   const uint32_t *colors[2] = {
      (const uint32_t *) readback_ptr,
      (const uint32_t *) readback_ptr + W * H,
   };
   failures |= check_case("two-attachments/three-rects", (uint32_t *) colors[0],
                          0x11223344u, pack_color(1.f, 0.f, 0.f, 1.f), rects, 3, 1);
   failures |= check_case("two-attachments/three-rects", (uint32_t *) colors[1],
                          0x55667788u, pack_color(0.f, 1.f, 0.f, 1.f), rects, 3, 1);

   vkDestroyFramebuffer(c->dev, fb, NULL);
   vkDestroyRenderPass(c->dev, rp, NULL);
   for (uint32_t i = 0; i < 2; i++) {
      vkDestroyImageView(c->dev, views[i], NULL);
      vkDestroyImage(c->dev, images[i], NULL);
      vkFreeMemory(c->dev, image_mems[i], NULL);
   }
   vkUnmapMemory(c->dev, readback_mem);
   vkUnmapMemory(c->dev, staging_mem);
   vkDestroyBuffer(c->dev, readback, NULL);
   vkDestroyBuffer(c->dev, staging, NULL);
   vkFreeMemory(c->dev, readback_mem, NULL);
   vkFreeMemory(c->dev, staging_mem, NULL);
   return failures;
}

static int
test_multiview(struct ctx *c)
{
   const uint32_t layers = 3;
   const VkDeviceSize bytes = (VkDeviceSize) W * H * 4;
   VkDeviceMemory image_mem, staging_mem, readback_mem;
   VkImage image;
   VkImageView view;
   VkBuffer staging, readback;
   void *staging_ptr, *readback_ptr;
   int failures = 0;

   image = create_image(c, layers, &image_mem);
   view = create_view(c, image, layers);
   staging = create_buffer(c, bytes * layers, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           &staging_mem);
   readback = create_buffer(c, bytes * layers, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            &readback_mem);
   CHECK(vkMapMemory(c->dev, staging_mem, 0, VK_WHOLE_SIZE, 0, &staging_ptr));
   CHECK(vkMapMemory(c->dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &readback_ptr));

   VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &ref,
   };
   VkRenderPassMultiviewCreateInfo mv = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO,
      .subpassCount = 1,
      .pViewMasks = &(uint32_t) { 0x7 },
      .correlationMaskCount = 1,
      .pCorrelationMasks = &(uint32_t) { 0x7 },
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .pNext = &mv,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &rp));

   VkFramebufferCreateInfo fci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = layers,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(c->dev, &fci, NULL, &fb));

   VkClearRect rects[2] = {
      { .rect = { { 64, 32 }, { 192, 96 } }, .baseArrayLayer = 0, .layerCount = 3 },
      { .rect = { { 300, 280 }, { 96, 160 } }, .baseArrayLayer = 0, .layerCount = 3 },
   };
   VkClearAttachment clear = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .colorAttachment = 0,
      .clearValue = { .color = { .float32 = { 0.f, 0.f, 1.f, 1.f } } },
   };

   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   transition(c, image, layers, VK_IMAGE_LAYOUT_UNDEFINED,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   uint32_t *p = staging_ptr;
   for (uint32_t i = 0; i < W * H * layers; i++)
      p[i] = 0x99aabbccu;
   VkBufferImageCopy copy = {
      .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseArrayLayer = 0, .layerCount = layers },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyBufferToImage(c->cb, staging, image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   transition(c, image, layers, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = { { 0, 0 }, { W, H } },
   };
   vkCmdBeginRenderPass(c->cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdClearAttachments(c->cb, 1, &clear, 2, rects);
   vkCmdEndRenderPass(c->cb);

   barrier_pass_to_copy(c, image, VK_IMAGE_ASPECT_COLOR_BIT, layers,
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

   copy = (VkBufferImageCopy) {
      .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseArrayLayer = 0, .layerCount = layers },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyImageToBuffer(c->cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback, 1, &copy);
   CHECK(vkEndCommandBuffer(c->cb));
   submit_and_wait(c);

   failures |= check_case("multiview/two-rects", (uint32_t *) readback_ptr,
                          0x99aabbccu, pack_color(0.f, 0.f, 1.f, 1.f),
                          rects, 2, layers);

   vkDestroyFramebuffer(c->dev, fb, NULL);
   vkDestroyRenderPass(c->dev, rp, NULL);
   vkDestroyImageView(c->dev, view, NULL);
   vkDestroyImage(c->dev, image, NULL);
   vkFreeMemory(c->dev, image_mem, NULL);
   vkUnmapMemory(c->dev, readback_mem);
   vkUnmapMemory(c->dev, staging_mem);
   vkDestroyBuffer(c->dev, readback, NULL);
   vkDestroyBuffer(c->dev, staging, NULL);
   vkFreeMemory(c->dev, readback_mem, NULL);
   vkFreeMemory(c->dev, staging_mem, NULL);
   return failures;
}

static VkImage
create_ds_image(struct ctx *c, VkDeviceMemory *mem)
{
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(c->dev, &ici, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(c->dev, image, &req);
   *mem = alloc_memory(c, req.size, c->device_mem);
   CHECK(vkBindImageMemory(c->dev, image, *mem, 0));
   return image;
}

static VkImageView
create_ds_view(struct ctx *c, VkImage image)
{
   VkImageViewCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   VkImageView view;
   CHECK(vkCreateImageView(c->dev, &vi, NULL, &view));
   return view;
}

static void
transition_ds(struct ctx *c, VkImage image, VkImageLayout old_layout,
              VkImageLayout new_layout)
{
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   };
   if (old_layout == VK_IMAGE_LAYOUT_UNDEFINED)
      barrier.srcAccessMask = 0;
   else
      barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT |
                              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   if (new_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   else if (new_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
      barrier.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   else
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);
}

static int
test_d32s8(struct ctx *c)
{
   const VkDeviceSize depth_bytes = (VkDeviceSize) W * H * 4;
   const VkDeviceSize stencil_bytes = (VkDeviceSize) W * H;
   VkDeviceMemory image_mem, readback_mem;
   VkImage image;
   VkImageView view;
   VkBuffer readback;
   void *readback_ptr;
   int failures = 0;

   image = create_ds_image(c, &image_mem);
   view = create_ds_view(c, image);
   readback = create_buffer(c, depth_bytes + stencil_bytes,
                            VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback_mem);
   CHECK(vkMapMemory(c->dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &readback_ptr));

   VkAttachmentDescription att = {
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
      .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
   };
   VkAttachmentReference ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .pDepthStencilAttachment = &ref,
   };
   VkRenderPassCreateInfo rpci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &att,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(c->dev, &rpci, NULL, &rp));

   VkFramebufferCreateInfo fci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = rp,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = W,
      .height = H,
      .layers = 1,
   };
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(c->dev, &fci, NULL, &fb));

   VkClearRect rects[2] = {
      { .rect = { { 16, 16 }, { 160, 96 } }, .baseArrayLayer = 0, .layerCount = 1 },
      { .rect = { { 320, 256 }, { 128, 192 } }, .baseArrayLayer = 0, .layerCount = 1 },
   };
   VkClearAttachment clear = {
      .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
      .colorAttachment = 0,
      .clearValue = { .depthStencil = { .depth = 0.75f, .stencil = 0xa5 } },
   };

   CHECK(vkBeginCommandBuffer(c->cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   transition_ds(c, image, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   VkClearDepthStencilValue initial = {
      .depth = 0.25f,
      .stencil = 0x5a,
   };
   VkImageSubresourceRange range = {
      .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
      .baseMipLevel = 0,
      .levelCount = 1,
      .baseArrayLayer = 0,
      .layerCount = 1,
   };
   vkCmdClearDepthStencilImage(c->cb, image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               &initial, 1, &range);
   transition_ds(c, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

   VkRenderPassBeginInfo rpbi = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = rp,
      .framebuffer = fb,
      .renderArea = { { 0, 0 }, { W, H } },
   };
   vkCmdBeginRenderPass(c->cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdClearAttachments(c->cb, 1, &clear, 2, rects);
   vkCmdEndRenderPass(c->cb);

   barrier_pass_to_copy(c, image,
                        VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                        1, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

   VkBufferImageCopy copies[2] = {
      { .bufferOffset = 0,
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                              .baseArrayLayer = 0, .layerCount = 1 },
        .imageExtent = { W, H, 1 } },
      { .bufferOffset = depth_bytes,
        .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT,
                              .baseArrayLayer = 0, .layerCount = 1 },
        .imageExtent = { W, H, 1 } },
   };
   vkCmdCopyImageToBuffer(c->cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          readback, 2, copies);
   CHECK(vkEndCommandBuffer(c->cb));
   submit_and_wait(c);

   const uint32_t *depth = readback_ptr;
   const uint8_t *stencil = (const uint8_t *) readback_ptr + depth_bytes;
   const uint32_t depth_initial = 0x3e800000u; /* 0.25f */
   const uint32_t depth_clear = 0x3f400000u;   /* 0.75f */
   uint32_t bad_depth = 0, bad_stencil = 0;
   for (uint32_t y = 0; y < H; y++) {
      for (uint32_t x = 0; x < W; x++) {
         bool cleared = in_rect(x, y, &rects[0]) || in_rect(x, y, &rects[1]);
         uint32_t i = y * W + x;
         if (depth[i] != (cleared ? depth_clear : depth_initial)) {
            if (bad_depth < 3)
               printf("  depth mismatch x=%u y=%u got=0x%08x expected=0x%08x\n",
                      x, y, depth[i], cleared ? depth_clear : depth_initial);
            bad_depth++;
         }
         if (stencil[i] != (cleared ? 0xa5 : 0x5a)) {
            if (bad_stencil < 3)
               printf("  stencil mismatch x=%u y=%u got=0x%02x expected=0x%02x\n",
                      x, y, stencil[i], cleared ? 0xa5 : 0x5a);
            bad_stencil++;
         }
      }
   }
   printf("d32s8/two-rects: bad_depth=%u bad_stencil=%u => %s\n", bad_depth,
          bad_stencil, bad_depth == 0 && bad_stencil == 0 ? "PASS" : "FAIL");
   failures |= bad_depth != 0 || bad_stencil != 0;

   vkDestroyFramebuffer(c->dev, fb, NULL);
   vkDestroyRenderPass(c->dev, rp, NULL);
   vkDestroyImageView(c->dev, view, NULL);
   vkDestroyImage(c->dev, image, NULL);
   vkFreeMemory(c->dev, image_mem, NULL);
   vkUnmapMemory(c->dev, readback_mem);
   vkDestroyBuffer(c->dev, readback, NULL);
   vkFreeMemory(c->dev, readback_mem, NULL);
   return failures;
}

int
main(void)
{
   struct ctx c = {};
   init_ctx(&c);
   int failures = 0;
   failures |= test_two_attachments(&c);
   failures |= test_multiview(&c);
   failures |= test_d32s8(&c);
   vkDestroyCommandPool(c.dev, c.pool, NULL);
   vkDestroyDevice(c.dev, NULL);
   vkDestroyInstance(c.inst, NULL);
   printf("RESULT: %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures != 0;
}
