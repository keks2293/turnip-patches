/*
 * CPU-side price of the MSRTSS path per dynamic render pass, A740, record-only.
 *
 * Every vkCmdBeginRendering of a pass whose attachments go through
 * VK_EXT_multisampled_render_to_single_sampled re-runs the MSRTSS attachment
 * setup (tu_device.cc tu_setup_dynamic_msrtss -> tu_init_msrtss_attachments):
 * per fake attachment a memset, vk_image_init, tu_image_init and
 * tu_image_view_init.  The memory itself is device-cached -
 * tu_get_msrtss_temporary() reuses dev->msrtss_depth_temporary /
 * msrtss_color_temporary while the size fits - so there is no GEM churn after
 * the first pass and the per-begin cost is the struct/layout/view init only.
 * The backlog lead this bench prices asks whether that init is worth a
 * 0080-style memo keyed on (format, extent, samples, layers, num_views).
 *
 * Method: the two arms differ in what the app declares, nothing else.  Arm A
 * records a plain dynamic pass on a single-sample colour image with a 1x
 * pipeline.  Arm B records the same pass with
 * VkMultisampledRenderToSingleSampledInfoEXT in the VkRenderingInfo pNext
 * chain (enable, rasterizationSamples 4) and a 4x pipeline - the shape the
 * driver treats as MSRTSS (rasterizationSamples != image sample count,
 * tu_pass.cc tu_setup_dynamic_render_pass), and the shape the Specification
 * describes: multisampled rendering stored to a single-sampled attachment.
 * The pipeline sample counts differ because the arms declare different
 * subpass sample counts; each pipeline is bound once per recording, so its
 * cost divides by the pass count and cannot reach the per-pass delta.
 *
 * Nothing is submitted inside the timed region - recording is pure driver CPU
 * work and the GPU clock is not involved, so this is the cmd-cost-bench
 * instrument, not a GPU bench: no clock wrap, pinned core, CLOCK_MONOTONIC_RAW,
 * one command buffer reset between iterations (the reset is outside the timed
 * region; the timed region is exactly the recording of the passes).  After the
 * measurement one pass of each arm is submitted and waited, so a shape that is
 * broken at submit time fails the bench loudly instead of pricing itself
 * quietly; that smoke submit is not a correctness claim - the validation layer
 * run separately is what says legality, by this repo's usual rule.
 *
 * Arms alternate per round inside one process (even rounds A,B; odd rounds
 * B,A), which cancels machine drift the way the ABBA ICD pairs do; the score
 * is the median of the per-round differences and the sign count says whether
 * the difference is stable.  A delta under the round-to-round spread of the
 * arms is not a result by this repo's own rule; the numbers are for that call,
 * not for a claim.
 *
 *   MSRTSS_ROUNDS=<n>  rounds (default 9)
 *   MSRTSS_PASSES=<n>  passes per timed recording (default 64)
 *   MSRTSS_W=<n> MSRTSS_H=<n>  render area (default 1920x1080, a real frame
 *                              size: the dynamic pass searches tile widths up
 *                              to the framebuffer width on every begin, and
 *                              both arms pay it)
 *   MSRTSS_CORE=<n>   cpu to pin to (default 3)
 *   MSRTSS_LOAD=<n>   0 DONT_CARE, 1 CLEAR (default), 2 LOAD
 *   MSRTSS_STORE=<n>  0 DONT_CARE, 1 STORE (default)
 *                     The load/store pair the arms bind; the matrix over it
 *                     decomposes the delta into begin-side machinery (the part
 *                     an init memo could reach) and the end-of-pass resolve
 *                     emission (inherent to the extension's semantics).
 *
 * Output: a header line, the per-round numbers, per-arm medians, and a RESULT
 * line with the median delta and the sign count.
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
                 (int) r_);                                              \
         exit(1);                                                         \
      }                                                                   \
   } while (0)

static uint32_t w = 1920, h = 1080;
static uint32_t rounds = 9, passes = 64;
static int core = 3;
/* The load/store decomposition knobs: the MSRTSS arm's delta against the plain
 * arm is the whole record-path difference, and where it sits decides whether an
 * attachment-init memo can reach any of it.  DONT_CARE/DONT_CARE removes the
 * end-of-pass resolve and the begin-of-pass unresolve; CLEAR/STORE keeps the
 * resolve only; LOAD/STORE keeps both.  Both arms use the same pair, so the
 * plain arm stays the baseline of every cell. */
static VkAttachmentLoadOp g_loadop = VK_ATTACHMENT_LOAD_OP_CLEAR;
static VkAttachmentStoreOp g_storeop = VK_ATTACHMENT_STORE_OP_STORE;

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static int
cmp_double(const void *a, const void *b)
{
   double x = *(const double *) a, y = *(const double *) b;
   return (x > y) - (x < y);
}

static double
percentile_d(double *sorted, uint32_t n, uint32_t pct)
{
   if (!n)
      return 0.0;
   return sorted[(uint64_t) (n - 1) * pct / 100u];
}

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

/* The attachment both arms bind: single-sampled, so the MSRTSS arm is the one
 * whose subpass renders at rasterizationSamples into driver temporaries. */
struct Img {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
};
static struct Img img;

static void
create_image(void)
{
   memset(&img, 0, sizeof(img));
   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = VK_FORMAT_R8G8B8A8_UNORM,
                          .extent = { w, h, 1 },
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                          .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                       NULL, &img.img));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, img.img, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = dev_mem_type },
                          NULL, &img.mem));
   CHECK(vkBindImageMemory(device, img.img, img.mem, 0));

   CHECK(vkCreateImageView(device,
                           &(VkImageViewCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                              .image = img.img,
                              .viewType = VK_IMAGE_VIEW_TYPE_2D,
                              .format = VK_FORMAT_R8G8B8A8_UNORM,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              } },
                           NULL, &img.view));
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

/* One pipeline per arm: the plain arm renders 1x, the MSRTSS arm's subpass
 * renders at the declared rasterizationSamples, and a pipeline whose sample
 * count matches its subpass is legal under either reading of the rule. */
static VkPipeline
make_pipeline(VkSampleCountFlagBits samples)
{
   const VkShaderModule vs = create_module(a740_msrtss_bench_vert_spv,
                                           sizeof(a740_msrtss_bench_vert_spv) / sizeof(uint32_t));
   const VkShaderModule fs = create_module(a740_msrtss_bench_frag_spv,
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
      .x = 0, .y = 0, .width = (float) w, .height = (float) h,
      .minDepth = 0.0f, .maxDepth = 1.0f,
   };
   const VkRect2D sc = { .offset = { 0, 0 }, .extent = { w, h } };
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
      .rasterizationSamples = samples,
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

static VkPipeline pipe_plain, pipe_msrtss;
static VkCommandPool pool;
static VkCommandBuffer cb;

enum { ARM_PLAIN, ARM_MSRTSS, N_ARMS };

static void
record_passes(VkCommandBuffer cmd, int arm)
{
   VkClearValue cv = {0};
   cv.color.float32[0] = 1.0f;
   cv.color.float32[3] = 1.0f;
   const VkRenderingAttachmentInfo att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = img.view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = g_loadop,
      .storeOp = g_storeop,
      .clearValue = cv,
   };
   const VkMultisampledRenderToSingleSampledInfoEXT msrtss = {
      .sType = VK_STRUCTURE_TYPE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_INFO_EXT,
      .multisampledRenderToSingleSampledEnable = VK_TRUE,
      .rasterizationSamples = VK_SAMPLE_COUNT_4_BIT,
   };
   const VkRenderingInfo ri = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .pNext = arm == ARM_MSRTSS ? (const void *)&msrtss : NULL,
      .renderArea = { { 0, 0 }, { w, h } },
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &att,
   };

   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                     arm == ARM_MSRTSS ? pipe_msrtss : pipe_plain);
   for (uint32_t i = 0; i < passes; i++) {
      vkCmdBeginRendering(cmd, &ri);
      vkCmdDraw(cmd, 3, 1, 0, 0);
      vkCmdEndRendering(cmd);
   }
}

static double
measure_arm(int arm)
{
   CHECK(vkResetCommandBuffer(cb, 0));
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));
   const uint64_t t0 = now_ns();
   record_passes(cb, arm);
   const uint64_t t1 = now_ns();
   CHECK(vkEndCommandBuffer(cb));
   return (double)(t1 - t0) / (double)passes;
}

/* One pass of each arm, submitted and waited: the instrument proves its own
 * shapes execute instead of pricing them quietly.  Not a correctness claim. */
static void
smoke_submit(void)
{
   CHECK(vkResetCommandBuffer(cb, 0));
   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));
   record_passes(cb, ARM_PLAIN);
   record_passes(cb, ARM_MSRTSS);
   CHECK(vkEndCommandBuffer(cb));
   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cb },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
}

int
main(void)
{
   const char *e;
   if ((e = getenv("MSRTSS_ROUNDS")))
      rounds = (uint32_t) strtoul(e, NULL, 0);
   if ((e = getenv("MSRTSS_PASSES")))
      passes = (uint32_t) strtoul(e, NULL, 0);
   if ((e = getenv("MSRTSS_W")))
      w = (uint32_t) strtoul(e, NULL, 0);
   if ((e = getenv("MSRTSS_H")))
      h = (uint32_t) strtoul(e, NULL, 0);
   if ((e = getenv("MSRTSS_CORE")))
      core = (int) strtol(e, NULL, 0);
   if ((e = getenv("MSRTSS_LOAD"))) {
      const int v = (int) strtol(e, NULL, 0);
      g_loadop = v == 0 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE :
                v == 2 ? VK_ATTACHMENT_LOAD_OP_LOAD :
                         VK_ATTACHMENT_LOAD_OP_CLEAR;
   }
   if ((e = getenv("MSRTSS_STORE"))) {
      const int v = (int) strtol(e, NULL, 0);
      g_storeop = v == 0 ? VK_ATTACHMENT_STORE_OP_DONT_CARE :
                    VK_ATTACHMENT_STORE_OP_STORE;
   }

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

   VkPhysicalDeviceMultisampledRenderToSingleSampledFeaturesEXT msrtss_feat = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_FEATURES_EXT,
      .multisampledRenderToSingleSampled = VK_TRUE,
   };
   const VkPhysicalDeviceVulkan13Features v13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &msrtss_feat,
      .dynamicRendering = VK_TRUE,
   };

   const char *dev_exts[] = { "VK_EXT_multisampled_render_to_single_sampled" };
   const float prio = 1.0f;
   CHECK(vkCreateDevice(phys,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .pNext = &v13,
                           .enabledExtensionCount = 1,
                           .ppEnabledExtensionNames = dev_exts,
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
   pipe_plain = make_pipeline(VK_SAMPLE_COUNT_1_BIT);
   pipe_msrtss = make_pipeline(VK_SAMPLE_COUNT_4_BIT);

   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                .queueFamilyIndex = qfamily },
                             NULL, &pool));
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &cb));

   printf("device=%s area=%ux%u rounds=%u passes=%u core=%d load=%d store=%d\n",
          props.deviceName, w, h, rounds, passes, core, (int) g_loadop, (int) g_storeop);

   double *arm_plain = calloc(rounds, sizeof(*arm_plain));
   double *arm_msrtss = calloc(rounds, sizeof(*arm_msrtss));
   double *deltas = calloc(rounds, sizeof(*deltas));
   if (!arm_plain || !arm_msrtss || !deltas)
      return 1;

   int neg = 0;
   for (uint32_t r = 0; r < rounds; r++) {
      double a, b;
      if (r & 1) {
         /* Odd rounds run B first: the pair (A,B),(B,A) cancels drift. */
         b = measure_arm(ARM_MSRTSS);
         a = measure_arm(ARM_PLAIN);
      } else {
         a = measure_arm(ARM_PLAIN);
         b = measure_arm(ARM_MSRTSS);
      }
      arm_plain[r] = a;
      arm_msrtss[r] = b;
      deltas[r] = b - a;
      if (deltas[r] < 0)
         neg++;
      printf("round=%u plain_ns=%.1f msrtss_ns=%.1f delta_ns=%.1f\n",
             r, a, b, deltas[r]);
   }

   qsort(arm_plain, rounds, sizeof(*arm_plain), cmp_double);
   qsort(arm_msrtss, rounds, sizeof(*arm_msrtss), cmp_double);
   qsort(deltas, rounds, sizeof(*deltas), cmp_double);

   smoke_submit();

   printf("plain_median_ns=%.1f p5=%.1f p95=%.1f\n",
          percentile_d(arm_plain, rounds, 50),
          percentile_d(arm_plain, rounds, 5),
          percentile_d(arm_plain, rounds, 95));
   printf("msrtss_median_ns=%.1f p5=%.1f p95=%.1f\n",
          percentile_d(arm_msrtss, rounds, 50),
          percentile_d(arm_msrtss, rounds, 5),
          percentile_d(arm_msrtss, rounds, 95));
   printf("RESULT: median_delta_ns=%.1f neg=%d/%u smoke=OK\n",
          percentile_d(deltas, rounds, 50), neg, rounds);

   free(arm_plain);
   free(arm_msrtss);
   free(deltas);
   return 0;
}