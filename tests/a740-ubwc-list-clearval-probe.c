/*
 * Clear-value gate for the format-list classes 0011/0012 newly make
 * UBWC-compatible (R16_*, R10G10B10A2_*, and the _SFLOAT members of the
 * TYPELESS classes).  Those patches' one stated risk is that the driver does
 * not compare UBWC fast-clear metadata against the format interpretation, so
 * a wrong clear value would only show where an application clears a list
 * image and then reads it through the same bits.  A fill-copy roundtrip
 * cannot catch that; a clear can.
 *
 * For each case: a mutable image with a format list, and a control image of
 * the same base format with no list.  Both are cleared with the same value
 * through two legal paths - vkCmdClearColorImage, and a zero-draw render pass
 * with LOAD_OP_CLEAR/STORE_OP_STORE - then copied to a host buffer and
 * compared byte-for-byte.  The list image and the control must agree: same
 * clear, same format, same bytes.  For the SFLOAT classes the expected IEEE
 * bit pattern is also asserted outright (VkClearColorValue float32 into an
 * _SFLOAT format is an exact encoding, defined by the Specification).
 *
 * This probe is a control on any line, with or without 0011/0012: without
 * them the lists lose UBWC and the clears take the plain path, which must
 * still agree with the control.
 *
 * Exit code 0 when every case matches, 1 on any mismatch, 2 on setup error.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 64
#define H 32

#define CHECK(x)                                                          \
   do {                                                                   \
      VkResult r_ = (x);                                                  \
      if (r_ != VK_SUCCESS) {                                             \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,    \
                 #x, (int)r_);                                            \
         exit(2);                                                         \
      }                                                                   \
   } while (0)

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static uint32_t queue_family;

struct fmt_case {
   const char *name;
   VkFormat base;
   VkFormat list[4];
   uint32_t nlist;
   uint32_t bpt;         /* bytes per texel */
   int exact_bits;       /* assert the IEEE pattern, not just control parity */
};

static const struct fmt_case cases[] = {
   /* 0012: the _SFLOAT members join the integer TYPELESS classes. */
   {"R32G32B32A32_SFLOAT+int list", VK_FORMAT_R32G32B32A32_SFLOAT,
    {VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT,
     VK_FORMAT_R32G32B32A32_SFLOAT}, 3, 16, 1},
   {"R32_SFLOAT+int list", VK_FORMAT_R32_SFLOAT,
    {VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT, VK_FORMAT_R32_SFLOAT}, 3, 4, 1},
   {"R16G16_SFLOAT+int list", VK_FORMAT_R16G16_SFLOAT,
    {VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SFLOAT}, 2, 4, 1},
   /* 0011: R16 and packed 10-bit join the compat table. */
   {"R16_UNORM+int list", VK_FORMAT_R16_UNORM,
    {VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16_UNORM}, 3, 2, 0},
   {"R10G10B10A2_UNORM+UINT list", VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    {VK_FORMAT_A2B10G10R10_UINT_PACK32,
     VK_FORMAT_A2B10G10R10_UNORM_PACK32}, 2, 4, 0},
};

/* The clear colour, as float32 words: 0.25, -1.5, 3.75, 0.125. */
static const float clear_f[4] = {0.25f, -1.5f, 3.75f, 0.125f};

static uint32_t
find_memory(uint32_t bits, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(phys, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((bits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "no memory type\n");
   exit(2);
}

static VkDeviceMemory
alloc_and_bind(VkDeviceSize size, uint32_t type, VkBuffer b, VkImage im)
{
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = type,
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(device, &ai, NULL, &mem));
   if (b)
      CHECK(vkBindBufferMemory(device, b, mem, 0));
   else
      CHECK(vkBindImageMemory(device, im, mem, 0));
   return mem;
}

static VkImage
make_image(VkFormat base, const VkFormat *list, uint32_t n, VkDeviceSize *size)
{
   VkImageFormatListCreateInfo li = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .viewFormatCount = n,
      .pViewFormats = list,
   };
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = n ? (const void *)&li : NULL,
      .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = base,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage im;
   CHECK(vkCreateImage(device, &ici, NULL, &im));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, im, &req);
   *size = req.size;
   return im;
}

/* Expected cleared bytes of one texel, per format class. */
static uint16_t
f32_to_f16(float f)
{
   uint32_t x;
   memcpy(&x, &f, 4);
   uint32_t sign = (x >> 16) & 0x8000;
   int32_t exp = (int32_t)((x >> 23) & 0xff) - 127 + 15;
   uint32_t man = x & 0x7fffff;
   if (exp <= 0) /* subnormal or zero: not needed for these constants */
      return sign;
   if (exp >= 31)
      return sign | 0x7c00;
   return (uint16_t)(sign | ((uint32_t)exp << 10) | (man >> 13));
}

static void
expected_texel(const struct fmt_case *c, uint8_t *out)
{
   uint32_t w[4];
   memcpy(w, clear_f, sizeof(w));
   switch (c->base) {
   case VK_FORMAT_R32G32B32A32_SFLOAT:
   case VK_FORMAT_R32_SFLOAT:
      memcpy(out, w, c->bpt);
      break;
   case VK_FORMAT_R16G16_SFLOAT: {
      /* R16G16_SFLOAT stores half floats, not the top half of float32. */
      uint16_t h[2] = {f32_to_f16(clear_f[0]), f32_to_f16(clear_f[1])};
      memcpy(out, h, 4);
      break;
   }
   default:
      /* UNORM/packed classes: the control comparison is the verdict here,
       * the spec quantisation of a clear colour is not re-derived. */
      memset(out, 0, c->bpt);
      break;
   }
}

/* One clear-readback cycle: clear both images through path `mode`, copy to
 * host, return 0 on byte parity (and, for exact_bits, on the IEEE pattern). */
static int
one_cycle(const struct fmt_case *c, VkImage list_im, VkImage ctl_im, int mode)
{
   size_t bytes = (size_t)W * H * c->bpt;

   VkCommandBufferAllocateInfo cai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(device, &cai, &cb));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb, &bi));

   VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
   VkRenderPass rp = VK_NULL_HANDLE;
   VkFramebuffer fb_list = VK_NULL_HANDLE, fb_ctl = VK_NULL_HANDLE;

   if (mode == 0) {
      /* vkCmdClearColorImage on both. */
      for (int i = 0; i < 2; i++) {
         VkImage im = i ? ctl_im : list_im;
         VkImageMemoryBarrier to_dst = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .image = im,
            .subresourceRange = range,
         };
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                              NULL, 1, &to_dst);
         VkClearColorValue cv;
         memcpy(cv.float32, clear_f, sizeof(cv.float32));
         vkCmdClearColorImage(cb, im, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              &cv, 1, &range);
      }
   } else {
      /* Zero-draw render pass, LOAD_OP_CLEAR / STORE_OP_STORE, on both. */
      VkAttachmentDescription ad = {
         .format = c->base,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      };
      VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
      VkSubpassDescription sd = {
         .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
         .colorAttachmentCount = 1,
         .pColorAttachments = &ref,
      };
      VkSubpassDependency dep = {
         .srcSubpass = VK_SUBPASS_EXTERNAL,
         .dstSubpass = 0,
         .srcStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT,
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
      };
      VkRenderPassCreateInfo rpci = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
         .attachmentCount = 1,
         .pAttachments = &ad,
         .subpassCount = 1,
         .pSubpasses = &sd,
         .dependencyCount = 1,
         .pDependencies = &dep,
      };
      CHECK(vkCreateRenderPass(device, &rpci, NULL, &rp));

      VkImageView vi_list, vi_ctl;
      VkImageViewCreateInfo vci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = c->base,
         .subresourceRange = range,
      };
      vci.image = list_im;
      CHECK(vkCreateImageView(device, &vci, NULL, &vi_list));
      vci.image = ctl_im;
      CHECK(vkCreateImageView(device, &vci, NULL, &vi_ctl));

      VkFramebufferCreateInfo fbi = {
         .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
         .renderPass = rp,
         .attachmentCount = 1,
         .width = W,
         .height = H,
         .layers = 1,
      };
      fbi.pAttachments = &vi_list;
      CHECK(vkCreateFramebuffer(device, &fbi, NULL, &fb_list));
      fbi.pAttachments = &vi_ctl;
      CHECK(vkCreateFramebuffer(device, &fbi, NULL, &fb_ctl));

      VkClearValue cv;
      memcpy(cv.color.float32, clear_f, sizeof(cv.color.float32));
      VkRenderPassBeginInfo rpi = {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp,
         .renderArea = {{0, 0}, {W, H}},
         .clearValueCount = 1,
         .pClearValues = &cv,
      };
      rpi.framebuffer = fb_list;
      vkCmdBeginRenderPass(cb, &rpi, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdEndRenderPass(cb); /* zero draws: the clear is the content */
      rpi.framebuffer = fb_ctl;
      vkCmdBeginRenderPass(cb, &rpi, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdEndRenderPass(cb);
   }

   /* Read both back. */
   uint8_t *host[2];
   VkBuffer bufs[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
   VkDeviceMemory mems[2];
   for (int i = 0; i < 2; i++) {
      VkImage im = i ? ctl_im : list_im;
      VkImageMemoryBarrier to_src = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
         .srcAccessMask = mode == 0 ? VK_ACCESS_TRANSFER_WRITE_BIT
                                    : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
         .oldLayout = mode == 0 ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                                : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .newLayout = mode == 0 ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .image = im,
         .subresourceRange = range,
      };
      if (mode != 0) {
         /* The RP ended in finalLayout TRANSFER_SRC_OPTIMAL; only ordering
          * is needed here, no layout change. */
         to_src.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      }
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &to_src);

      VkBufferCreateInfo bci = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = bytes,
         .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      };
      CHECK(vkCreateBuffer(device, &bci, NULL, &bufs[i]));
      VkMemoryRequirements req;
      vkGetBufferMemoryRequirements(device, bufs[i], &req);
      mems[i] = alloc_and_bind(req.size,
                               find_memory(req.memoryTypeBits,
                                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
                               bufs[i], VK_NULL_HANDLE);

      VkBufferImageCopy bic = {
         .bufferRowLength = W,
         .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
         .imageOffset = {0, 0, 0},
         .imageExtent = {W, H, 1},
      };
      vkCmdCopyImageToBuffer(cb, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             bufs[i], 1, &bic);
   }
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   for (int i = 0; i < 2; i++)
      CHECK(vkMapMemory(device, mems[i], 0, bytes, 0, (void **)&host[i]));

   int rc = 0;
   size_t bad = 0;
   size_t first = (size_t)-1;
   for (size_t b = 0; b < bytes; b++)
      if (host[0][b] != host[1][b]) {
         if (first == (size_t)-1)
            first = b;
         bad++;
      }
   if (bad) {
      printf("  MISMATCH list vs control: %zu/%zu bytes differ, first at %zu "
             "(list=%02x ctl=%02x)\n",
             bad, bytes, first, host[0][first], host[1][first]);
      rc = 1;
   }

   if (c->exact_bits && !rc) {
      /* Assert the IEEE pattern on the list image directly. */
      uint8_t want[16];
      expected_texel(c, want);
      size_t tbad = 0;
      for (uint32_t t = 0; t < W * H; t++)
         if (memcmp(host[0] + (size_t)t * c->bpt, want, c->bpt)) {
            if (!tbad)
               printf("  MISMATCH vs IEEE pattern: texel %u got", t);
            tbad++;
         }
      if (tbad) {
         printf(" %zu/%u texels wrong\n", tbad, W * H);
         rc = 1;
      }
   }

   for (int i = 0; i < 2; i++) {
      vkUnmapMemory(device, mems[i]);
      vkFreeMemory(device, mems[i], NULL);
      vkDestroyBuffer(device, bufs[i], NULL);
   }
   vkFreeCommandBuffers(device, pool, 1, &cb);
   if (fb_list) vkDestroyFramebuffer(device, fb_list, NULL);
   if (fb_ctl) vkDestroyFramebuffer(device, fb_ctl, NULL);
   if (rp) vkDestroyRenderPass(device, rp, NULL);
   return rc;
}

int
main(void)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_API_VERSION_1_1,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t n = 1;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, &phys));

   uint32_t qn;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties qprops[8];
   qn = 8;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qprops);
   for (uint32_t i = 0; i < qn; i++)
      if (qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         queue_family = i;
         break;
      }

   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = queue_family,
      .queueCount = 1,
   };
   float pf = 1.0f;
   qci.pQueuePriorities = &pf;
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(phys, &dci, NULL, &device));
   vkGetDeviceQueue(device, queue_family, 0, &queue);

   VkCommandPoolCreateInfo cpi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = queue_family,
   };
   CHECK(vkCreateCommandPool(device, &cpi, NULL, &pool));

   int fails = 0;
   for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct fmt_case *c = &cases[i];
      VkDeviceSize s_list, s_ctl;
      VkImage list_im = make_image(c->base, c->list, c->nlist, &s_list);
      VkImage ctl_im = make_image(c->base, NULL, 0, &s_ctl);
      uint32_t mt = find_memory(0xffffffff,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      alloc_and_bind(s_list, mt, VK_NULL_HANDLE, list_im);
      alloc_and_bind(s_ctl, mt, VK_NULL_HANDLE, ctl_im);

      printf("%-30s memreq list=0x%llx control=0x%llx  list %s\n", c->name,
             (unsigned long long)s_list, (unsigned long long)s_ctl,
             s_list > (VkDeviceSize)W * H * c->bpt ? "keeps UBWC metadata"
                                                  : "is linear");
      /* The control is mutable-without-list, i.e. compatible with every
       * view, so the driver must keep it castable and reports it linear;
       * the verdict is the byte parity below, not the memreq equality. */

      for (int mode = 0; mode < 2; mode++) {
         printf("  %s: ", mode == 0 ? "vkCmdClearColorImage" : "zero-draw RP clear");
         int rc = one_cycle(c, list_im, ctl_im, mode);
         printf("%s\n", rc ? "FAIL" : "PASS");
         fails += rc;
      }
   }

   printf("%s: %d failing case(s)\n", fails ? "RESULT: FAIL" : "RESULT: PASS",
          fails);
   return fails ? 1 : 0;
}
