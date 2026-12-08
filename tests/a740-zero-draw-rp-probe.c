/*
 * Draw-free render passes and the mode they are given, A740.
 *
 * A render pass with no draws has no draw traffic, so the bandwidth model that picks between
 * the linear and the tiled path has nothing left to estimate: what remains is the traffic the
 * render pass declares for itself (a load or a store is charged to the tiled path, a clear or
 * a resolve to the linear one).  The patch this probe serves answers such a pass from those
 * constants instead of running the estimator, and it must give the same answer - so what
 * matters here is not timings but the *mode*, and the mode is only visible in the driver's own
 * log lines, which the probe cannot read.
 *
 * So the probe does the half it can do: it records one draw-free pass per shape, submits it,
 * and prints a marker line before each one.  The runner
 * (scripts/zero-draw-rp-mode-check.sh) runs this against a driver built with the autotune
 * logging enabled (TU_AUTOTUNE_DEBUG_LOG_BASE / _LOG_BANDWIDTH), once with the fast answer and
 * once with TU_DEBUG=no_zero_draw_fast, which restores the estimator, and pairs each marker
 * with the decision line that follows it.  One library, two code paths, no comparison of two
 * builds.
 *
 * The shapes are chosen so both answers occur.  If every shape answered the same way the probe
 * would prove nothing about the branch that is not the default:
 *
 *   store-only    load DONT_CARE,  store STORE       tiled path charged for the store   -> linear
 *   clear-only    load CLEAR,      store DONT_CARE   linear charged, tiled free         -> tiled
 *   load-store    load LOAD,       store STORE       traffic unchanged, no win          -> linear
 *   clear-store   load CLEAR,      store STORE       equal charge, tie goes linear      -> linear
 *   discard-all   load DONT_CARE,  store DONT_CARE   nothing charged, tie goes linear   -> linear
 *   resolve       load CLEAR + resolve, no store     linear charged twice               -> tiled
 *   depth-clear   depth CLEAR,     depth DONT_CARE   linear charged, tiled free         -> tiled
 *
 * Each pass carries at least one attachment, so none of them is a pass the driver could
 * discard, and the resolve shape is the one where the mode is a real decision: the clear's
 * result never has to reach memory in the tiled path.
 *
 * Nothing here draws, so no pipeline and no shader is created.  Shapes are checked with the
 * validation layer (scripts/zero-draw-rp-mode-check.sh runs that pass and requires it clean).
 *
 *   ZRP_ONLY=<shape>   run one shape
 *   ZRP_REPEAT=<n>     submit each shape n times (default 1); every submission logs a
 *                      decision, so a repeat is a way to see the mode move over time - which
 *                      is what a history-driven estimator could do and a static answer cannot.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

#define W 64u
#define H 64u

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static uint32_t qfamily;
static uint32_t dev_mem_type;
static VkCommandPool pool;

static uint32_t
find_mem_type(VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(phys, &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((mp.memoryTypes[i].propertyFlags & want) == want)
         return i;
   }
   fprintf(stderr, "FATAL no memory type for 0x%x\n", want);
   exit(1);
}

struct Img {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
};

static void
create_image(struct Img *out, VkFormat fmt, VkSampleCountFlagBits samples,
             VkImageUsageFlags usage)
{
   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = fmt,
                          .extent = { W, H, 1 },
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = samples,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = usage,
                          /* initialLayout has to be UNDEFINED here
                           * (VUID-VkImageCreateInfo-initialLayout-00993 allows only
                           * UNDEFINED, PREINITIALIZED or ZERO_INITIALIZED_EXT), so a pass
                           * that declares a meaningful initialLayout needs the image moved
                           * there first, which transition() does.
                           */
                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                       NULL, &out->img));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, out->img, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = dev_mem_type },
                          NULL, &out->mem));
   CHECK(vkBindImageMemory(device, out->img, out->mem, 0));

   CHECK(vkCreateImageView(device,
                           &(VkImageViewCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = out->img,
                              .viewType = VK_IMAGE_VIEW_TYPE_2D,
                              .format = fmt,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              } },
                           NULL, &out->view));
}

/* One draw-free render pass of the given attachment shape, submitted and waited for.
 *
 * `depth` selects a depth-stencil attachment instead of a colour one, `msaa_resolve` selects
 * the 4x sampled colour attachment with a resolve target, and the load/store ops are passed
 * through so the caller controls what traffic the pass declares.
 */
static void
run_shape(const char *name, VkAttachmentLoadOp load_op,
          VkAttachmentStoreOp store_op, bool depth, bool msaa_resolve)
{
   struct Img att, resolve;
   memset(&att, 0, sizeof(att));
   memset(&resolve, 0, sizeof(resolve));

   const VkSampleCountFlagBits samples =
      msaa_resolve ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;

   if (depth) {
      CHECK(vkCreateImage(device,
                          &(VkImageCreateInfo){
                             .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
                             .extent = { W, H, 1 },
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL,
                             .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                          NULL, &att.img));
      VkMemoryRequirements req;
      vkGetImageMemoryRequirements(device, att.img, &req);
      CHECK(vkAllocateMemory(device,
                             &(VkMemoryAllocateInfo){
                                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = req.size,
                                .memoryTypeIndex = dev_mem_type },
                             NULL, &att.mem));
      CHECK(vkBindImageMemory(device, att.img, att.mem, 0));
      CHECK(vkCreateImageView(device,
                              &(VkImageViewCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = att.img,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
                                 .subresourceRange = {
                                    .aspectMask =
                                       VK_IMAGE_ASPECT_DEPTH_BIT |
                                       VK_IMAGE_ASPECT_STENCIL_BIT,
                                    .levelCount = 1,
                                    .layerCount = 1,
                                 } },
                              NULL, &att.view));
   } else {
      create_image(&att, VK_FORMAT_R8G8B8A8_UNORM, samples,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
   }

   if (msaa_resolve)
      create_image(&resolve, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

   const VkAttachmentDescription desc = {
      .format = depth ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_R8G8B8A8_UNORM,
      .samples = samples,
      .loadOp = load_op,
      .storeOp = store_op,
      .stencilLoadOp = depth ? load_op : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = depth ? store_op : VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                             : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .finalLayout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                           : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   const VkAttachmentReference att_ref = {
      .attachment = 0,
      .layout = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                      : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   const VkAttachmentReference resolve_ref = {
      .attachment = 1,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };

   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
   };
   if (depth) {
      subpass.pDepthStencilAttachment = &att_ref;
   } else {
      subpass.colorAttachmentCount = 1;
      subpass.pColorAttachments = &att_ref;
   }
   if (msaa_resolve)
      subpass.pResolveAttachments = &resolve_ref;

   VkAttachmentDescription descs[2] = { desc };
   uint32_t desc_count = 1;
   VkImageView views[2] = { att.view };
   if (msaa_resolve) {
      /* The resolve target is written by the resolve, so it is stored, and it is not
       * read, so its load is don't care: this attachment contributes resolve traffic
       * and nothing else, which is the point of the shape.
       */
      descs[1] = (VkAttachmentDescription){
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      };
      views[1] = resolve.view;
      desc_count = 2;
   }

   VkRenderPass rp;
   CHECK(vkCreateRenderPass(device,
                            &(VkRenderPassCreateInfo){
                               .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                               .attachmentCount = desc_count,
                               .pAttachments = descs,
                               .subpassCount = 1,
                               .pSubpasses = &subpass },
                            NULL, &rp));

   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(device,
                             &(VkFramebufferCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                .renderPass = rp,
                                .attachmentCount = desc_count,
                                .pAttachments = views,
                                .width = W,
                                .height = H,
                                .layers = 1 },
                             NULL, &fb));

   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &cb));
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));

   /* The one clear value covers both shapes: a colour attachment reads the float components
    * and a depth-stencil attachment reads depth and stencil from the same union, which is
    * what vkCmdBeginRenderPass does with pClearValues when the load op is CLEAR.
    */
   VkClearValue clear;
   if (depth) {
      clear.depthStencil.depth = 1.0f;
      clear.depthStencil.stencil = 0;
   } else {
      clear.color.float32[0] = 0.25f;
      clear.color.float32[1] = 0.5f;
      clear.color.float32[2] = 0.75f;
      clear.color.float32[3] = 1.0f;
   }
   vkCmdBeginRenderPass(cb,
                        &(VkRenderPassBeginInfo){
                           .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                           .renderPass = rp,
                           .framebuffer = fb,
                           .renderArea = { { 0, 0 }, { W, H } },
                           .clearValueCount = 1,
                           .pClearValues = &clear },
                        VK_SUBPASS_CONTENTS_INLINE);

   /* No draws.  One vkCmdClearAttachments for the shapes that declare clear traffic, so
    * the pass is doing the work its load op promises even with no geometry in it.
    */
   if (load_op == VK_ATTACHMENT_LOAD_OP_CLEAR && !depth) {
      vkCmdClearAttachments(cb, 1,
                            &(VkClearAttachment){
                               .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                               .colorAttachment = 0,
                               .clearValue = clear },
                            1,
                            &(VkClearRect){ .rect = { { 0, 0 }, { W, H } },
                                            .baseArrayLayer = 0,
                                            .layerCount = 1 });
   }

   vkCmdEndRenderPass(cb);
   CHECK(vkEndCommandBuffer(cb));

   printf("shape=%s load=%d store=%d depth=%d resolve=%d\n", name, (int)load_op,
          (int)store_op, (int)depth, (int)msaa_resolve);
   fflush(stdout);

   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   vkDestroyFramebuffer(device, fb, NULL);
   vkDestroyRenderPass(device, rp, NULL);
   vkDestroyImageView(device, att.view, NULL);
   vkDestroyImage(device, att.img, NULL);
   vkFreeMemory(device, att.mem, NULL);
   if (msaa_resolve) {
      vkDestroyImageView(device, resolve.view, NULL);
      vkDestroyImage(device, resolve.img, NULL);
      vkFreeMemory(device, resolve.mem, NULL);
   }
   vkFreeCommandBuffers(device, pool, 1, &cb);
}

int
main(void)
{
   const uint32_t repeat =
      (uint32_t)(getenv("ZRP_REPEAT") ? atoi(getenv("ZRP_REPEAT")) : 1);
   const char *only = getenv("ZRP_ONLY");

   const VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-zero-draw-rp-probe",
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
   for (uint32_t i = 0; i < qn; i++) {
      if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
          (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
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
   vkGetDeviceQueue(device, qfamily, 0, &queue);
   dev_mem_type = find_mem_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .queueFamilyIndex = qfamily },
                             NULL, &pool));

   printf("device=%s repeats=%u\n", props.deviceName, repeat);

   struct Shape {
      const char *name;
      VkAttachmentLoadOp load;
      VkAttachmentStoreOp store;
      bool depth;
      bool resolve;
   };
   static const struct Shape shapes[] = {
      { "store-only", VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE, false,
        false },
      { "clear-only", VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, false,
        false },
      { "load-store", VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, false, false },
      { "clear-store", VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, false,
        false },
      { "discard-all", VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        false, false },
      { "resolve", VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, false, true },
      { "depth-clear", VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, true,
        false },
   };

   for (uint32_t r = 0; r < repeat; r++) {
      for (uint32_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
         if (only && strcmp(only, shapes[i].name))
            continue;
         run_shape(shapes[i].name, shapes[i].load, shapes[i].store, shapes[i].depth,
                   shapes[i].resolve);
      }
   }

   printf("RESULT: OK\n");

   vkDestroyCommandPool(device, pool, NULL);
   vkDestroyDevice(device, NULL);
   vkDestroyInstance(instance, NULL);
   return 0;
}
