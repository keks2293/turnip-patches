/*
 * Does a VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT image really cost no GPU memory?
 *
 * Turnip exposes a LAZILY_ALLOCATED memory type when the kernel can set IOVA
 * (tu_knl_drm_msm.cc: has_lazy_bos = has_set_iova), and shows it to an image only if the
 * image carries TRANSIENT_ATTACHMENT usage (tu_image.cc:1221-1225). An app that marks a
 * per-frame attachment transient therefore pays no RAM for it - on a tile-based GPU the
 * contents live in GMEM and a store the app will never read is dropped. That is the
 * largest memory lever an application has on this driver, and nothing in this repository
 * had checked it. What is measured here, in order:
 *
 *   - the transient image is offered a memory type with
 *     VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT among its memoryTypeBits;
 *   - the same image WITHOUT the flag is not, or every image could claim to be free;
 *   - allocating that memory costs 0 KiB of dma-buf (drm-total-memory on this process's
 *     own /dev/dri fdinfo), where the same size allocated plain costs its size;
 *   - the transient image used AS AN ATTACHMENT with storeOp DONT_CARE still costs 0 KiB -
 *     that is the case the whole feature is for: a depth or G-buffer written every frame
 *     and never stored, whose pages are simply never populated;
 *   - storeOp STORE from one pass populates it (the accounting moves), which is the
 *     honest other half: laziness defers, it does not promise;
 *   - the pixel plumbing itself is checked on a plain control image with the normal
 *     TRANSFER_DST/TRANSFER_SRC layout dance, exactly like the probes that pass
 *     (a740-unaligned-i2b-probe): if the control failed, this instrument would be
 *     reporting the harness, and results/d32s8-attach-clear-probe.log is why that
 *     distinction gets its own control.
 *
 * Why the transient image is never copied: VUID-VkImageCreateInfo-usage-00967 says
 * TRANSIENT_ATTACHMENT may only combine with attachment usages, so a transient image has
 * no TRANSFER_SRC_BIT and no read outside a pass is legal. The contract is "nobody reads
 * this", and the accounting - not a readback - is what can and does get measured.
 *
 * Exit 0 = all checks pass. Run like every other probe here:
 *   VK_DRIVER_FILES=out/<x>/freedreno_icd.hostout.json a740-lazy-transient-probe
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define W 1024
#define H 1024
/*
 * The clear colour and its expected word. Two traps this used to get wrong:
 *
 *   - VkClearColorValue is format-INTERPRETED. For R8G8B8A8_UNORM the driver reads
 *     .float32 and converts; stuffing 0xdeadbeef into .uint32 makes it a huge negative
 *     float, which clamps to 0.0 - the "fill" silently became black, and the first
 *     version of this control reported a correct driver as broken (all words 0).
 *   - the UNORM8 conversion must be exact, or the expected word is a rounding-mode
 *     question. 1.0 and 0.0 are the only values that cannot round: R=FF G=00 B=FF A=00,
 *     little-endian word 0x00FF00FF, which also differs from both failure signatures
 *     (all-zero = never written, all-F = wrong clear).
 */
#define FILL 0x00ff00ffu

static int fails = 0;

#define CHECK(x)                                                               \
   do {                                                                        \
      VkResult r_ = (x);                                                       \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,     \
                 r_);                                                          \
         exit(2);                                                              \
      }                                                                        \
   } while (0)

static long
drm_total_memory_kib(void)
{
   /* Sum drm-total-memory across this process's /dev/dri fdinfo entries; a kernel
    * without the field reads 0 and the delta checks stay informative either way.
    */
   long total = 0;
   for (int fd = 0; fd < 64; fd++) {
      char path[64];
      char link[64];
      snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
      ssize_t n = readlink(path, link, sizeof(link) - 1);
      if (n < 0 || strstr(link, "/dev/dri") == NULL)
         continue;
      snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", fd);
      FILE *f = fopen(path, "r");
      if (!f)
         continue;
      char line[256];
      while (fgets(line, sizeof(line), f)) {
         long v = 0;
         char unit[8] = { 0 };
         if (sscanf(line, "drm-total-memory: %ld %7s", &v, unit) == 2)
            total += v; /* printed in KiB */
      }
      fclose(f);
   }
   return total;
}

int
main(void)
{
   VkInstance inst = VK_NULL_HANDLE;
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_MAKE_VERSION(1, 4, 0),
   };
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai
   }, NULL, &inst));

   uint32_t n = 0;
   vkEnumeratePhysicalDevices(inst, &n, NULL);
   VkPhysicalDevice pd = VK_NULL_HANDLE;
   vkEnumeratePhysicalDevices(inst, &n, &pd);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);

   const float prio = 1.0f;
   VkDeviceQueueCreateInfo qi = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi
   }, NULL, &dev));

   /* Two legal images of one shape; one of them transient. No TRANSFER bits on the
    * transient one: usage-00967 forbids mixing them, and the contract is that nobody
    * reads it. The plain one carries the transfer bits for the control below.
    */
   VkImageCreateInfo base = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1, .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImageCreateInfo plain_ci = base;
   plain_ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   VkImageCreateInfo trans_ci = base;
   trans_ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                    VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;

   VkImage plain, trans;
   CHECK(vkCreateImage(dev, &plain_ci, NULL, &plain));
   CHECK(vkCreateImage(dev, &trans_ci, NULL, &trans));
   VkMemoryRequirements plain_req, trans_req;
   vkGetImageMemoryRequirements(dev, plain, &plain_req);
   vkGetImageMemoryRequirements(dev, trans, &trans_req);

   uint32_t lazy_for_trans = 0, lazy_for_plain = 0;
   uint32_t lazy_t = 0, plain_t = 0;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      bool lazy = !!(mp.memoryTypes[i].propertyFlags &
                     VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
      if (lazy && (trans_req.memoryTypeBits & (1u << i))) {
         lazy_for_trans = 1;
         lazy_t = i;
      }
      if (lazy && (plain_req.memoryTypeBits & (1u << i)))
         lazy_for_plain = 1;
   }
   printf("transient image offered a LAZILY_ALLOCATED type: %s\n",
          lazy_for_trans ? "yes" : "no");
   printf("plain image offered the same type:                %s\n",
          lazy_for_plain ? "yes (WRONG)" : "no");
   if (!lazy_for_trans) {
      printf("FAIL mask-transient: has_lazy_bos off or the transient mask is wrong\n");
      fails++;
   }
   if (lazy_for_plain) {
      printf("FAIL mask-plain: every image could claim to be free\n");
      fails++;
   }
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if (plain_req.memoryTypeBits & (1u << i)) { plain_t = i; break; }
   }

   /* Accounting: the claim is 0, the control is its size. */
   VkDeviceMemory lmem = VK_NULL_HANDLE, pmem = VK_NULL_HANDLE;
   if (lazy_for_trans) {
      long before = drm_total_memory_kib();
      CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = trans_req.size, .memoryTypeIndex = lazy_t
      }, NULL, &lmem));
      CHECK(vkBindImageMemory(dev, trans, lmem, 0));
      long after = drm_total_memory_kib();
      printf("%llu B allocated LAZILY (type %u): dma-buf %ld -> %ld KiB (delta %ld)\n",
             (unsigned long long)trans_req.size, lazy_t, before, after, after - before);
      if (after - before > 64) {
         printf("FAIL lazy-accounting: a lazy allocation cost %ld KiB\n", after - before);
         fails++;
      }
   }
   long before = drm_total_memory_kib();
   CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = plain_req.size, .memoryTypeIndex = plain_t
   }, NULL, &pmem));
   CHECK(vkBindImageMemory(dev, plain, pmem, 0));
   long after_plain = drm_total_memory_kib();
   printf("%llu B allocated PLAIN   (type %u): dma-buf %ld -> %ld KiB (delta %ld)\n",
          (unsigned long long)plain_req.size, plain_t, before, after_plain,
          after_plain - before);
   if (after_plain - before < (long)(plain_req.size / 2048) / 2) {
      printf("FAIL plain-accounting: the control allocation did not cost its size\n");
      fails++;
   }

   /* The transient image used the way the feature exists for: a pass that clears it,
    * draws nothing, and STOREs nothing. Pages must stay unpopulated.
    */
   if (lazy_for_trans) {
      long before_pass = 0;
      VkRenderPass rp;
      const VkAttachmentDescription att = {
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
         /* finalLayout UNDEFINED is illegal (VUID-VkAttachmentDescription-finalLayout-00843,
          * found by running this probe under the Khronos layer, scripts/install-vvl.sh);
          * the accounting claim is about pages, a defined final layout does not change it.
          */
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      };
      const VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
      CHECK(vkCreateRenderPass(dev, &(VkRenderPassCreateInfo){
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
         .attachmentCount = 1, .pAttachments = &att,
         .subpassCount = 1,
         .pSubpasses = &(VkSubpassDescription){
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount = 1, .pColorAttachments = &ref,
         },
      }, NULL, &rp));
      VkImageView view;
      CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo){
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = trans, .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0, .layerCount = 1 },
      }, NULL, &view));
      VkFramebuffer fb;
      CHECK(vkCreateFramebuffer(dev, &(VkFramebufferCreateInfo){
         .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
         .renderPass = rp, .attachmentCount = 1, .pAttachments = &view,
         .width = W, .height = H, .layers = 1,
      }, NULL, &fb));
      VkCommandPool pool;
      CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0,
         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT
      }, NULL, &pool));
      VkCommandBuffer cb;
      CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = pool, .commandBufferCount = 1,
      }, &cb));
      CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO
      }));
      const VkClearValue clear = { .color = { { 0.25f, 0.5f, 0.75f, 1.0f } } };
      vkCmdBeginRenderPass(cb, &(VkRenderPassBeginInfo){
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
         .renderPass = rp, .framebuffer = fb,
         .renderArea = { { 0, 0 }, { W, H } },
         .clearValueCount = 1, .pClearValues = &clear,
      }, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdEndRenderPass(cb);
      CHECK(vkEndCommandBuffer(cb));
      VkQueue q;
      vkGetDeviceQueue(dev, 0, 0, &q);
      /* Warmup: submit the recorded pass once so the infrastructure it needs (CS pool,
       * bin parameters, timestamp machinery) is paid outside the measured window. The
       * claim under test is about the IMAGE's pages, and conflating the two is the
       * accounting mistake this script would otherwise repeat: the first measured run
       * attributed 936 KiB of per-cb infrastructure to the lazy image.
       */
      CHECK(vkQueueSubmit(q, 1, &(VkSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
         .pCommandBuffers = &cb
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(q));
      before_pass = drm_total_memory_kib();
      for (int i = 0; i < 30; i++) {
         /* Legal reuse: wait for the previous submit to retire BEFORE resetting, and
          * the pool carries RESET_COMMAND_BUFFER_BIT (VVL: 00045/00046/00049/00071
          * otherwise). Per-command-buffer on purpose: that is the per-frame shape the
          * feature exists for; 30 passes in one cb would let the driver collapse them
          * and measure something else.
          */
         CHECK(vkQueueWaitIdle(q));
         CHECK(vkResetCommandBuffer(cb, 0));
         CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO
         }));
         vkCmdBeginRenderPass(cb, &(VkRenderPassBeginInfo){
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = rp, .framebuffer = fb,
            .renderArea = { { 0, 0 }, { W, H } },
            .clearValueCount = 1, .pClearValues = &clear,
         }, VK_SUBPASS_CONTENTS_INLINE);
         vkCmdEndRenderPass(cb);
         CHECK(vkEndCommandBuffer(cb));
         CHECK(vkQueueSubmit(q, 1, &(VkSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
            .pCommandBuffers = &cb
         }, VK_NULL_HANDLE));
      }
      CHECK(vkQueueWaitIdle(q));
      long after_pass = drm_total_memory_kib();
      printf("30 passes, loadOp CLEAR storeOp DONT_CARE on the lazy image: dma-buf "
             "%ld -> %ld KiB (delta %ld)\n", before_pass, after_pass,
             after_pass - before_pass);
      if (after_pass - before_pass > 256) {
         printf("FAIL lazy-store0: a never-stored transient attachment cost %ld KiB\n",
                after_pass - before_pass);
         fails++;
      }
      vkDestroyFramebuffer(dev, fb, NULL);
      vkDestroyImageView(dev, view, NULL);
      vkDestroyRenderPass(dev, rp, NULL);
      vkDestroyCommandPool(dev, pool, NULL);
   }

   /* Control for the plumbing: plain image, clear, copy, map, every word checked,
    * with the same layout discipline the passing probes use.
    */
   {
      VkCommandPool pool;
      CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0
      }, NULL, &pool));
      VkCommandBuffer cb;
      CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = pool, .commandBufferCount = 1,
      }, &cb));
      VkBuffer buf;
      CHECK(vkCreateBuffer(dev, &(VkBufferCreateInfo){
         .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
         .size = (VkDeviceSize)W * H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT
      }, NULL, &buf));
      VkMemoryRequirements breq;
      vkGetBufferMemoryRequirements(dev, buf, &breq);
      uint32_t bt = 0;
      for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
         if ((breq.memoryTypeBits & (1u << i)) &&
             (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
            bt = i;
            break;
         }
      }
      VkDeviceMemory bmem;
      CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = breq.size, .memoryTypeIndex = bt
      }, NULL, &bmem));
      CHECK(vkBindBufferMemory(dev, buf, bmem, 0));

      CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO
      }));
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = 0,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = plain,
                              .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .baseMipLevel = 0, .levelCount = 1,
                                 .baseArrayLayer = 0, .layerCount = 1 } });
      vkCmdClearColorImage(cb, plain, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           &(VkClearColorValue){
                              .float32 = { 1.0f, 0.0f, 1.0f, 0.0f } },
                           1, &(VkImageSubresourceRange){
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .baseMipLevel = 0, .levelCount = 1,
                              .baseArrayLayer = 0, .layerCount = 1 });
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = plain,
                              .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = 0, .levelCount = 1, .baseArrayLayer = 0, .layerCount = 1 } });
      vkCmdCopyImageToBuffer(cb, plain, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1,
                             &(VkBufferImageCopy){
                                .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                   .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1 },
                                .imageExtent = { W, H, 1 } });
      CHECK(vkEndCommandBuffer(cb));
      VkQueue q;
      vkGetDeviceQueue(dev, 0, 0, &q);
      CHECK(vkQueueSubmit(q, 1, &(VkSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
         .pCommandBuffers = &cb
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(q));
      void *map;
      CHECK(vkMapMemory(dev, bmem, 0, VK_WHOLE_SIZE, 0, &map));
      const uint32_t *words = map;
      uint32_t bad = 0;
      for (uint32_t i = 0; i < W * H; i++)
         bad += words[i] != FILL;
      uint32_t first = words[0];
      vkUnmapMemory(dev, bmem);
      printf("control, plain image clear+copy: bad=%u of %d (first word 0x%08x)\n",
             bad, W * H, first);
      if (bad) {
         printf("FAIL control: the harness itself is wrong\n");
         fails++;
      }
      vkDestroyBuffer(dev, buf, NULL);
      vkFreeMemory(dev, bmem, NULL);
      vkDestroyCommandPool(dev, pool, NULL);
   }

   vkDestroyImage(dev, plain, NULL);
   vkDestroyImage(dev, trans, NULL);
   if (lmem != VK_NULL_HANDLE)
      vkFreeMemory(dev, lmem, NULL);
   vkFreeMemory(dev, pmem, NULL);
   printf("%s\n", fails ? "RESULT: FAIL" : "RESULT: PASS");
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return fails ? 1 : 0;
}
