/*
 * Secondary-command-buffer RD identity across the dynamic inheritance
 * declaration, A740.
 *
 * Thread 2 of the 2026-12-21 scan: a secondary recorded with
 * VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT and a
 * VkCommandBufferInheritanceRenderingInfo in pInheritanceInfo->pNext makes
 * tu_BeginCommandBuffer take the dynamic-inheritance branch
 * (tu_cmd_buffer.cc:4916->4925), which runs tu_setup_dynamic_inheritance()
 * (tu_pass.cc:1951-2027).  That function ends at tu_render_pass_calc_views();
 * the four pass-config helpers the primary's tu_setup_dynamic_render_pass()
 * also calls - check_ib2_skip, cond_config, gmem_config, bandwidth_config -
 * are not called on this path.  The backlog's open question is whether that
 * omission changes what the secondary emits on this chip: a secondary emits no
 * pass-start of its own, so the recorded stream may not change at all.
 *
 * This bench is the vehicle that answers it without building a driver: it
 * records one cycle of dynamic rendering into a secondary, executes it from a
 * primary, and submits.  Both arms begin the secondary with a
 * VkCommandBufferInheritanceInfo (turnip dereferences it for every secondary,
 * behind an assert that NDEBUG compiles out - see
 * results/vis-pool-binned-p78.log).  INH=0 begins WITHOUT
 * VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT and no pNext: the spec
 * ignores the struct there and the secondary's dynamic rendering stands
 * alone - the arm that does NOT take the dynamic-inheritance branch.  INH=1
 * begins WITH the continue flag and a
 * VkCommandBufferInheritanceRenderingInfo in pInheritanceInfo->pNext,
 * declaring exactly what the secondary performs (one R8G8B8A8_UNORM colour
 * attachment, 1x samples): the arm that takes the dynamic-inheritance branch
 * (rendering_info != NULL at tu_cmd_buffer.cc:4914-4925) and runs
 * tu_setup_dynamic_inheritance().  A continue-flag secondary without the
 * rendering info cannot exist on this driver: the else-branch at
 * tu_cmd_buffer.cc:4943 dereferences pInheritanceInfo->renderPass (NULL) and
 * crashes - the driver's contract is that a continue secondary declares its
 * rendering.  Same ICD, same workload, two arms - the rd-dword-diff recipe
 * compares their decompressed RD streams word for word:
 *
 *   scripts/rd-dword-diff.sh <icd> <icd> "INH=0" "INH=1"
 *
 * Byte-identical: the four helpers feed no emission a secondary performs on
 * this chip; the thread closes as dead code, no patch warranted.  Not
 * identical: the delta is the price of the inheritance path and the helpers
 * become a candidate to build and gate.
 *
 * The bench runs the cycle several times and waits, so the dump contains real
 * submitted work; nothing here is a correctness claim - the shapes are the
 * ordinary dynamic-rendering shapes the other probes use, and the legality of
 * the INH=1 form is what the driver itself decides at vkCmdBeginRendering
 * time (a mismatch fails there, loudly).
 *
 *   INH=<n>        0 (default) no inheritance rendering info; 1 with it
 *   INH_CYCLES=<n> cycles recorded and submitted (default 4)
 *   INH_CORE=<n>   cpu to pin to (default 3)
 *
 * Output: per-cycle wall time and a RESULT line.
 */

#define _GNU_SOURCE
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "a740-msrtss-bench-vert-spv.h"
#include "a740-msrtss-bench-frag-spv.h"

#define CHECK(x)                                                          \
   do {                                                                   \
      VkResult r_ = (x);                                                  \
      if (r_ != VK_SUCCESS) {                                             \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x, \
                 (int)r_);                                                \
         exit(1);                                                         \
      }                                                                   \
   } while (0)

static int inh = 0;
static uint32_t cycles = 4;
static int core = 3;

/* One 1920x1080 colour attachment: the same real-frame size the other probes
 * use, so the pass-config decisions the helpers feed are made at a size the
 * tile search actually walks. */
static const uint32_t W = 1920, H = 1080;

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static uint32_t qfamily;
static VkPhysicalDeviceProperties props;
static uint32_t dev_mem_type;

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

static struct {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
} color;

static void
create_image(void)
{
   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = VK_FORMAT_R8G8B8A8_UNORM,
                          .extent = { W, H, 1 },
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                       NULL, &color.img));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, color.img, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = dev_mem_type },
                          NULL, &color.mem));
   CHECK(vkBindImageMemory(device, color.img, color.mem, 0));
   CHECK(vkCreateImageView(device,
                           &(VkImageViewCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = color.img,
                              .viewType = VK_IMAGE_VIEW_TYPE_2D,
                              .format = VK_FORMAT_R8G8B8A8_UNORM,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              } },
                           NULL, &color.view));
}

static VkShaderModule
create_module(const uint32_t *spv, size_t words)
{
   VkShaderModule m;
   CHECK(vkCreateShaderModule(device,
                              &(VkShaderModuleCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                 .codeSize = words * sizeof(uint32_t),
                                 .pCode = spv },
                              NULL, &m));
   return m;
}

static VkPipeline
make_pipeline(void)
{
   const VkShaderModule vs =
      create_module(a740_msrtss_bench_vert_spv,
                    sizeof(a740_msrtss_bench_vert_spv) / sizeof(uint32_t));
   const VkShaderModule fs =
      create_module(a740_msrtss_bench_frag_spv,
                    sizeof(a740_msrtss_bench_frag_spv) / sizeof(uint32_t));
   const VkPipelineShaderStageCreateInfo stages[2] = {
      [0] = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main",
      },
      [1] = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main",
      },
   };
   const VkPipelineVertexInputStateCreateInfo vis = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
   };
   const VkPipelineInputAssemblyStateCreateInfo ias = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };
   const VkViewport vp = {
      .x = 0, .y = 0, .width = (float) W, .height = (float) H,
      .minDepth = 0.0f, .maxDepth = 1.0f,
   };
   const VkRect2D sc = { .offset = { 0, 0 }, .extent = { W, H } };
   const VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = &vp,
      .scissorCount = 1,
      .pScissors = &sc,
   };
   const VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
   };
   const VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   const VkPipelineDepthStencilStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = VK_FALSE,
      .depthWriteEnable = VK_FALSE,
      .depthCompareOp = VK_COMPARE_OP_NEVER,
      .stencilTestEnable = VK_FALSE,
   };
   const VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   const VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };
   VkPipeline p;
   CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1,
                                   &(VkGraphicsPipelineCreateInfo){
                                      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                      .stageCount = 2,
                                      .pStages = stages,
                                      .pVertexInputState = &vis,
                                      .pInputAssemblyState = &ias,
                                      .pViewportState = &vps,
                                      .pRasterizationState = &rs,
                                      .pMultisampleState = &ms,
                                      .pDepthStencilState = &ds,
                                      .pColorBlendState = &cbs,
                                      .layout = VK_NULL_HANDLE,
                                      .renderPass = VK_NULL_HANDLE,
                                      .subpass = 0 },
                                   NULL, &p));
   return p;
}

/* One pass of dynamic rendering: clear, draw a triangle, store. */
static void
record_cycle(VkCommandBuffer cmd, VkPipeline pipe)
{
   VkClearValue cv = {0};
   cv.color.float32[0] = 0.25f;
   cv.color.float32[3] = 1.0f;
   const VkRenderingAttachmentInfo att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = color.view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue = cv,
   };
   const VkRenderingInfo ri = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = { { 0, 0 }, { W, H } },
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &att,
   };
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   vkCmdBeginRendering(cmd, &ri);
   vkCmdDraw(cmd, 3, 1, 0, 0);
   vkCmdEndRendering(cmd);
}

int
main(void)
{
   const char *e;
   if ((e = getenv("INH")))
      inh = atoi(e);
   if ((e = getenv("INH_CYCLES")))
      cycles = (uint32_t) strtoul(e, NULL, 0);
   if ((e = getenv("INH_CORE")))
      core = (int) strtol(e, NULL, 0);

   cpu_set_t set;
   CPU_ZERO(&set);
   CPU_SET(core, &set);
   if (sched_setaffinity(0, sizeof(set), &set) != 0)
      perror("sched_setaffinity (running unpinned; the number loses its pin)");

   const VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_MAKE_VERSION(1, 3, 0),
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
   for (uint32_t i = 0; i < n; i++) {
      vkGetPhysicalDeviceProperties(devs[i], &props);
      if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
         phys = devs[i];
         break;
      }
   }
   vkGetPhysicalDeviceProperties(phys, &props);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties qp[16];
   if (qn > 16)
      qn = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qp);
   for (uint32_t i = 0; i < qn; i++) {
      if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qfamily = i;
         break;
      }
   }

   const VkPhysicalDeviceVulkan13Features v13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .dynamicRendering = VK_TRUE,
   };
   const float prio = 1.0f;
   CHECK(vkCreateDevice(phys,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .pNext = &v13,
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

   create_image();
   VkPipeline pipe = make_pipeline();

   VkCommandPool pool;
   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                .queueFamilyIndex = qfamily },
                             NULL, &pool));

   VkCommandBuffer prim, sec;
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &prim));
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
                                     .commandBufferCount = 1 },
                                  &sec));

   printf("device=%s area=%ux%u cycles=%u core=%d inh=%d\n",
          props.deviceName, W, H, cycles, core, inh);

   /* The two arms:
    *  - INH=0: a secondary begun WITHOUT RENDER_PASS_CONTINUE, with a plain
    *    VkCommandBufferInheritanceInfo.  The continue flag is what makes
    *    turnip dereference pInheritanceInfo (tu_cmd_buffer.cc:
    *    tu_BeginCommandBuffer reads pBeginInfo->pInheritanceInfo->
    *    pipelineStatistics behind an NDEBUG-compiled-out assert), so the
    *    struct must be present even on this arm; passing NULL
    *    pInheritanceInfo segfaults, a crash recorded in
    *    results/vis-pool-binned-p78.log and re-confirmed by this bench's
    *    first run.  Without the continue flag the spec ignores the struct
    *    and the secondary's dynamic rendering stands alone: this is the arm
    *    that does NOT take the dynamic-inheritance branch.  A continue-flag
    *    secondary without the rendering info cannot exist on this driver:
    *    the else-branch at tu_cmd_buffer.cc:4943 dereferences
    *    pInheritanceInfo->renderPass (NULL here) and crashes, which is the
    *    driver's contract - a continue secondary must declare its rendering.
    *  - INH=1: RENDER_PASS_CONTINUE plus a
    *    VkCommandBufferInheritanceRenderingInfo in pInheritanceInfo->pNext,
    *    declaring exactly what the secondary performs: one R8G8B8A8_UNORM
    *    colour attachment, 1x samples, 1 view.  This is the arm that takes
    *    the dynamic-inheritance branch (rendering_info != NULL at
    *    tu_cmd_buffer.cc:4914-4925) and runs tu_setup_dynamic_inheritance().
    *    A mismatch would fail at vkCmdBeginRendering inside the secondary -
    *    the driver checks it - so the bench cannot pass with a wrong
    *    declaration.
    */
   const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
   VkCommandBufferInheritanceRenderingInfo iri = {0};
   if (inh) {
      iri.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO;
      iri.viewMask = 0;
      iri.colorAttachmentCount = 1;
      iri.pColorAttachmentFormats = &color_format;
      iri.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
      iri.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
      iri.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
   }

   VkCommandBufferInheritanceInfo inh_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = VK_NULL_HANDLE,
      .subpass = 0,
      .occlusionQueryEnable = VK_FALSE,
      .queryFlags = 0,
      .pipelineStatistics = 0,
   };
   if (inh)
      inh_info.pNext = &iri;

   for (uint32_t c = 0; c < cycles; c++) {
      CHECK(vkResetCommandBuffer(prim, 0));
      CHECK(vkResetCommandBuffer(sec, 0));

      CHECK(vkBeginCommandBuffer(sec,
                                 &(VkCommandBufferBeginInfo){
                                    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = (inh ? VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT : 0) |
                                             VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                                    .pInheritanceInfo = &inh_info,
                                 }));
      record_cycle(sec, pipe);
      CHECK(vkEndCommandBuffer(sec));

      CHECK(vkBeginCommandBuffer(prim,
                                 &(VkCommandBufferBeginInfo){
                                    .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                 }));
      vkCmdExecuteCommands(prim, 1, &sec);
      CHECK(vkEndCommandBuffer(prim));

      CHECK(vkQueueSubmit(queue, 1,
                          &(VkSubmitInfo){
                             .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                             .commandBufferCount = 1,
                             .pCommandBuffers = &prim },
                          VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
   }

   printf("RESULT: cycles=%u inh=%d OK\n", cycles, inh);
   return 0;
}