/*
 * Clear-path cost benchmark for the generic-clear ordering question.
 * Compares driver builds on identical workloads:
 *   - upstream base     (generic clear everywhere, the racy fast path)
 *   - MR restrict       (generic clear off in passes with attachment loads)
 *   - CCU variant       (generic clear kept, CCU invalidate + WFI before it)
 *
 * The zero-draw bench (a740-mixedpass-bench) could not resolve differences
 * below ~1us per pass, so this one batches PASSES render passes between two
 * timestamp queries and reports per-pass ns.  Workloads, all over
 * 1024x1024 B8G8R8A8 + D32S8:
 *   clearall   - colour CLEAR + depth CLEAR, no draws (untouched by the MR)
 *   mixed      - colour CLEAR + depth LOAD, no draws  (the MR's shape)
 *   mixeddraw  - colour CLEAR + depth LOAD + one fullscreen draw
 *   frame      - two-pass chain: draw pass, then clear+load+draw pass,
 *                repeated - the realistic "new frame over old content" shape
 *
 * Timing: WARMUP + ITERS batches of PASSES passes, median/p5/p95 of
 * per-pass GPU ns (timestamp queries) and CPU ns (submit+wait).
 *
 * Build (container): gcc -O2 -Wall -o a740-clearpath-bench
 *    -I<tests dir with the spv headers> a740-clearpath-bench.c -lvulkan
 * Run: VK_DRIVER_FILES=<icd.json> ./a740-clearpath-bench
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "a740-lrz-tile-frag-spv.h"
#include "a740-lrz-tile-vert-spv.h"

#define CHECK(x)                                                              \
   do {                                                                        \
      VkResult r_ = (x);                                                       \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,     \
                 (int)r_);                                                     \
         exit(1);                                                              \
      }                                                                         \
   } while (0)

#define W 1024
#define H 1024
#define PASSES 32
#define WARMUP 20
#define ITERS 200

static int wl_mask = 0xF;
static int iters_n = ITERS, warmup_n = WARMUP;
static bool ts_off = false, draw_off = false, passes_small = false;

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

struct bench {
   VkDevice dev;
   VkQueue queue;
   VkCommandPool pool;
   VkCommandBuffer cb;
   VkImage color, depth;
   VkDeviceMemory color_mem, depth_mem;
   VkRenderPass rp_clear;  /* color CLEAR + depth CLEAR + draw */
   VkRenderPass rp_load;   /* color CLEAR + depth LOAD + draw */
   VkFramebuffer fb_clear, fb_load;
   VkPipelineLayout layout;
   VkPipeline pipe_clear, pipe_load;
   VkQueryPool query;
   double ts_period;
};

struct pc {
   float z;
   float pad[3];
   float color[4];
};

static VkShaderModule
mkshader(VkDevice dev, const uint32_t *spv, size_t n)
{
   VkShaderModule m;
   CHECK(vkCreateShaderModule(dev, &(VkShaderModuleCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = n,
      .pCode = spv,
   },
                              NULL, &m));
   return m;
}

static VkPipeline
mkpipe(struct bench *b, VkRenderPass rp)
{
   static const VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT,
                                                 VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo dyn = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dyn_states,
   };
   VkShaderModule vert =
      mkshader(b->dev, a740_lrz_tile_vert_spv, sizeof(a740_lrz_tile_vert_spv));
   VkShaderModule frag =
      mkshader(b->dev, a740_lrz_tile_frag_spv, sizeof(a740_lrz_tile_frag_spv));
   VkPipelineShaderStageCreateInfo stages[2] = {
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
      { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" },
   };
   VkGraphicsPipelineCreateInfo gpi = {
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .stageCount = 2,
      .pStages = stages,
      .pVertexInputState =
         &(VkPipelineVertexInputStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
         },
      .pInputAssemblyState =
         &(VkPipelineInputAssemblyStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
         },
      .pViewportState =
         &(VkPipelineViewportStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
         },
      .pRasterizationState =
         &(VkPipelineRasterizationStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth = 1.0f,
         },
      .pMultisampleState =
         &(VkPipelineMultisampleStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
         },
      .pDepthStencilState =
         &(VkPipelineDepthStencilStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .depthTestEnable = VK_TRUE,
            .depthWriteEnable = VK_TRUE,
            .depthCompareOp = VK_COMPARE_OP_LESS,
         },
      .pColorBlendState =
         &(VkPipelineColorBlendStateCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments =
               &(VkPipelineColorBlendAttachmentState) {
                  .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
               },
         },
      .pDynamicState = &dyn,
      .layout = b->layout,
      .renderPass = rp,
      .subpass = 0,
   };
   VkPipeline p;
   CHECK(vkCreateGraphicsPipelines(b->dev, VK_NULL_HANDLE, 1, &gpi, NULL, &p));
   return p;
}

/* One pass of the given kind. */
static void
emit_pass(struct bench *b, bool load_depth, bool draw, uint32_t z,
          float shade)
{
   VkClearValue clears[2] = {
      { .color = { 0.0f, 0.5f * shade, 0.0f, 1.0f } },
      { .depthStencil = { 1.0f, 0 } },
   };
   vkCmdBeginRenderPass(b->cb, &(VkRenderPassBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = load_depth ? b->rp_load : b->rp_clear,
      .framebuffer = load_depth ? b->fb_load : b->fb_clear,
      .renderArea = { .offset = { 0, 0 }, .extent = { W, H } },
      .clearValueCount = 2,
      .pClearValues = clears,
   }, VK_SUBPASS_CONTENTS_INLINE);
   if (draw) {
      vkCmdBindPipeline(b->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        load_depth ? b->pipe_load : b->pipe_clear);
      vkCmdSetViewport(b->cb, 0, 1,
                       &(VkViewport) { .x = 0, .y = 0, .width = (float)W,
                                       .height = (float)H, .minDepth = 0,
                                       .maxDepth = 1 });
      vkCmdSetScissor(b->cb, 0, 1,
                      &(VkRect2D) { .offset = { 0, 0 },
                                    .extent = { W, H } });
      struct pc pcv = { .z = z, .color = { shade, shade * 0.5f, 0, 1 } };
      vkCmdPushConstants(b->cb, b->layout,
                         VK_SHADER_STAGE_VERTEX_BIT |
                            VK_SHADER_STAGE_FRAGMENT_BIT,
                         0, sizeof(pcv), &pcv);
      vkCmdDraw(b->cb, 3, 1, 0, 0);
   }
   vkCmdEndRenderPass(b->cb);
}

static void
run_workload(struct bench *b, const char *name, int kind)
{
   uint64_t gpu[ITERS], cpu[ITERS];
   unsigned recorded = 0;

   for (int i = 0; i < warmup_n + iters_n; i++) {
      vkResetQueryPool(b->dev, b->query, 0, 2);
      uint64_t t0 = now_ns();

      CHECK(vkResetCommandBuffer(b->cb, 0));
      CHECK(vkBeginCommandBuffer(b->cb, &(VkCommandBufferBeginInfo) {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
      if (!ts_off)
         vkCmdWriteTimestamp(b->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             b->query, 0);
      int np = passes_small ? 1 : PASSES;
      for (int p = 0; p < np; p++) {
         switch (kind) {
         case 0: /* clearall, no draws */
            emit_pass(b, false, false, 0.5f, 1.0f);
            break;
         case 1: /* mixed, no draws */
            emit_pass(b, true, false, 0.5f, 1.0f);
            break;
         case 2: /* mixed + one draw */
            emit_pass(b, true, !draw_off, 0.5f, 0.25f + 0.5f * (p & 1));
            break;
         case 3: /* frame: draw pass then clear+load+draw pass */
            emit_pass(b, false, !draw_off, 0.75f, 0.5f);
            emit_pass(b, true, !draw_off, 0.5f, 0.75f);
            break;
         }
      }
      if (!ts_off)
         vkCmdWriteTimestamp(b->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             b->query, 1);
      CHECK(vkEndCommandBuffer(b->cb));

      VkSubmitInfo si = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &b->cb,
      };
      CHECK(vkQueueSubmit(b->queue, 1, &si, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(b->queue));
      uint64_t t1 = now_ns();

      uint64_t ts[2] = { 0, 0 };
      CHECK(vkGetQueryPoolResults(b->dev, b->query, 0, 2, sizeof(ts), ts,
                                  sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT |
                                  VK_QUERY_RESULT_WAIT_BIT));
      if (i >= warmup_n) {
         cpu[recorded] = (t1 - t0) / (passes_small ? 1 : PASSES);
         if (ts[1] >= ts[0])
            gpu[recorded] =
               (uint64_t)((double)(ts[1] - ts[0]) * b->ts_period /
                          (passes_small ? 1 : PASSES));
         recorded++;
      }
   }

   #define PCT(a, n, p)                                                       \
      ({                                                                       \
         uint64_t s[ITERS];                                                    \
         memcpy(s, a, sizeof(uint64_t) * (n));                                 \
         for (unsigned x = 1; x < (n); x++)                                    \
            for (unsigned y = x; y && s[y - 1] > s[y]; y--) {                  \
               uint64_t t = s[y];                                              \
               s[y] = s[y - 1];                                                \
               s[y - 1] = t;                                                   \
            }                                                                  \
         s[(unsigned)((long)(p) * (n) / 100)];                                 \
      })

   uint64_t gmed = PCT(gpu, recorded, 50), g5 = PCT(gpu, recorded, 5),
            g95 = PCT(gpu, recorded, 95);
   uint64_t cmed = PCT(cpu, recorded, 50), c5 = PCT(cpu, recorded, 5),
            c95 = PCT(cpu, recorded, 95);
   #undef PCT

   printf("%-10s gpu/pass med=%7llu p5=%7llu p95=%7llu | cpu/pass med=%7llu "
          "p5=%7llu p95=%7llu  (ns, %u batches x %d passes)\n",
          name, (unsigned long long)gmed, (unsigned long long)g5,
          (unsigned long long)g95, (unsigned long long)cmed,
          (unsigned long long)c5, (unsigned long long)c95, recorded, PASSES);
}

int
main(int argc, char **argv)
{
   const char *e = getenv("CP_WL");
   if (e) {
      wl_mask = 0;
      for (const char *q = e; *q; q++)
         if (*q >= '0' && *q <= '3')
            wl_mask |= 1 << (*q - '0');
   }
   if (getenv("CP_NOTS")) ts_off = true;
   if (getenv("CP_NODRAW")) draw_off = true;
   if (getenv("CP_1PASS")) passes_small = true;
   e = getenv("CP_ITERS");
   if (e) iters_n = atoi(e);
   e = getenv("CP_WARMUP");
   if (e) warmup_n = atoi(e);
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-clearpath-bench",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   },
                          NULL, &inst));

   uint32_t nd = 1;
   VkPhysicalDevice pd;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, &pd));
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("device: %s (chip_id 0x%08x) %dx%d\n", props.deviceName,
          props.deviceID, W, H);

   uint32_t nq = 16;
   VkQueueFamilyProperties queues[16];
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++)
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   if (qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos =
         &(VkDeviceQueueCreateInfo) {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = qf,
            .queueCount = 1,
            .pQueuePriorities = &prio,
         },
   },
                        NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t device_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if (mp.memoryTypes[i].propertyFlags &
          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
         device_mem = i;
         break;
      }

   struct bench b = { .dev = dev, .queue = queue };
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   },
                             NULL, &b.pool));
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = b.pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   },
                                  &b.cb));

   #define MKIMAGE(out, mem, fmt, usg)                                       \
      do {                                                                     \
         VkImageCreateInfo ici = {                                              \
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,                      \
            .format = fmt,                                                     \
            .extent = { W, H, 1 },                                             \
            .usage = usg,                                                    \
            .samples = VK_SAMPLE_COUNT_1_BIT,                                  \
            .arrayLayers = 1,                                                  \
            .mipLevels = 1,                                                    \
            .tiling = VK_IMAGE_TILING_OPTIMAL,                                 \
         };                                                                    \
         CHECK(vkCreateImage(dev, &ici, NULL, &(out)));                        \
         VkMemoryRequirements mr;                                              \
         vkGetImageMemoryRequirements(dev, out, &mr);                          \
         VkMemoryAllocateInfo mai = {                                           \
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,                   \
            .allocationSize = mr.size,                                         \
            .memoryTypeIndex = device_mem,                                     \
         };                                                                    \
         CHECK(vkAllocateMemory(dev, &mai, NULL, &(mem)));                     \
         CHECK(vkBindImageMemory(dev, out, mem, 0));                           \
      } while (0)

   MKIMAGE(b.color, b.color_mem, VK_FORMAT_B8G8R8A8_UNORM,
           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_TRANSFER_DST_BIT);
   MKIMAGE(b.depth, b.depth_mem, VK_FORMAT_D32_SFLOAT_S8_UINT,
           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
              VK_IMAGE_USAGE_TRANSFER_DST_BIT);

   VkAttachmentDescription atts[2] = {
      {
         .format = VK_FORMAT_B8G8R8A8_UNORM,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      },
      {
         .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
         .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
         .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
         .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      },
   };
   VkSubpassDescription sp = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments =
         &(VkAttachmentReference) {
            .attachment = 0,
            .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         },
      .pDepthStencilAttachment =
         &(VkAttachmentReference) {
            .attachment = 1,
            .layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
         },
   };
   VkSubpassDependency dep = {
      .srcSubpass = VK_SUBPASS_EXTERNAL,
      .dstSubpass = 0,
      .srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
   };
   for (int i = 0; i < 2; i++) {
      atts[1].loadOp = i ? VK_ATTACHMENT_LOAD_OP_LOAD
                         : VK_ATTACHMENT_LOAD_OP_CLEAR;
      CHECK(vkCreateRenderPass(dev, &(VkRenderPassCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
         .attachmentCount = 2,
         .pAttachments = atts,
         .subpassCount = 1,
         .pSubpasses = &sp,
         .dependencyCount = 1,
         .pDependencies = &dep,
      },
                               NULL, i ? &b.rp_load : &b.rp_clear));
   }

   VkImageView views[2];
   CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = b.color,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_B8G8R8A8_UNORM,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT },
   },
                           NULL, &views[0]));
   CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = b.depth,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = VK_FORMAT_D32_SFLOAT_S8_UINT,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT |
                                       VK_IMAGE_ASPECT_STENCIL_BIT },
   },
                           NULL, &views[1]));
   CHECK(vkCreateFramebuffer(dev, &(VkFramebufferCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = b.rp_clear,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = W,
      .height = H,
   },
                             NULL, &b.fb_clear));
   CHECK(vkCreateFramebuffer(dev, &(VkFramebufferCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = b.rp_load,
      .attachmentCount = 2,
      .pAttachments = views,
      .width = W,
      .height = H,
   },
                             NULL, &b.fb_load));

   VkPushConstantRange pcr = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = sizeof(struct pc),
   };
   CHECK(vkCreatePipelineLayout(dev, &(VkPipelineLayoutCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &pcr,
   },
                                NULL, &b.layout));
   b.pipe_clear = mkpipe(&b, b.rp_clear);
   b.pipe_load = mkpipe(&b, b.rp_load);

   CHECK(vkCreateQueryPool(dev, &(VkQueryPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = 2,
   },
                           NULL, &b.query));
   b.ts_period = props.limits.timestampPeriod;

   /* Give both attachments real, mapped content before the workloads: the
    * mixed workloads LOAD them, and loading never-written memory is its own
    * can of worms that would muddy the measurement.
    */
   CHECK(vkResetCommandBuffer(b.cb, 0));
   CHECK(vkBeginCommandBuffer(b.cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        2, (VkImageMemoryBarrier[]){
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .image = b.color,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT },
                           },
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .image = b.depth,
                              .subresourceRange = { .aspectMask =
                                   VK_IMAGE_ASPECT_DEPTH_BIT |
                                   VK_IMAGE_ASPECT_STENCIL_BIT },
                           },
                        });
   vkCmdClearColorImage(b.cb, b.color, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        &(VkClearColorValue) { .float32 = { 0, 0, 0, 1 } }, 1,
                        &(VkImageSubresourceRange) {
                           .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT });
   vkCmdClearDepthStencilImage(b.cb, b.depth,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               &(VkClearDepthStencilValue){ 1.0f, 0 }, 1,
                               &(VkImageSubresourceRange){
                                  .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT |
                                                VK_IMAGE_ASPECT_STENCIL_BIT,
                               });
   vkCmdPipelineBarrier(b.cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 2,
                        (VkImageMemoryBarrier[]){
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .newLayout =
                                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .image = b.color,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT },
                           },
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                           VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .newLayout =
                                 VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                              .image = b.depth,
                              .subresourceRange = { .aspectMask =
                                   VK_IMAGE_ASPECT_DEPTH_BIT |
                                   VK_IMAGE_ASPECT_STENCIL_BIT },
                           },
                        });
   CHECK(vkEndCommandBuffer(b.cb));
   {
      VkSubmitInfo isi = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &b.cb,
      };
      CHECK(vkQueueSubmit(b.queue, 1, &isi, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(b.queue));
   }

   if (wl_mask & 1) run_workload(&b, "clearall", 0);
   if (wl_mask & 2) run_workload(&b, "mixed", 1);
   if (wl_mask & 4) run_workload(&b, "mixeddraw", 2);
   if (wl_mask & 8) run_workload(&b, "frame", 3);
   return 0;
}