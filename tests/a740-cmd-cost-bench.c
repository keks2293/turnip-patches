/*
 * CPU-side record-cost census of the driver, A740.
 *
 * Recording commands is pure driver work: nothing is submitted, the GPU is idle, and the
 * time between vkBeginCommandBuffer and vkEndCommandBuffer belongs to the CPU alone.  That
 * makes it the one part of this driver that can be profiled on a host with no perf: instead
 * of sampling, this measures what it costs to record and subtracts what it cost to set up.
 *
 * It answers two questions:
 *
 *   - What does a recorded command cost, per command, on the ship line?  A command that
 *     costs microseconds of CPU is a problem for any client that records in the frame loop,
 *     which is what a translation layer does, and per-draw costs are how a driver's state
 *     machinery shows through the API.
 *   - Does the patch line cost more CPU than upstream to record the same thing?  Read the
 *     out/stock27 run first: 42 patches have shipped on the strength of GPU and memory
 *     prices, and this is the pass that finds a patch buying GPU time with CPU time.  It
 *     did not find one: the first census (results/cmd-cost-census.log, pinned core, ABBA against
 *     upstream) costs 30 ns more on a clear and 10 ns less on a dispatch, inside 2% of a frame's
 *     record budget either way.
 *
 * How the number is produced, because the first version of this instrument got it wrong in
 * two ways.  Recording thousands of commands into one command buffer measures the growth of
 * the command stream, not the cost of a command: the per-call number rose with the iteration
 * count, so the instrument was timing reallocation and page faults rather than the driver's
 * work per command.  So each cycle records CCB_PER_CB commands into its own command buffer
 * (small, like a real frame chunk), and every kind is measured twice, once with K commands
 * and once with none; the difference divided by the number of commands is the marginal cost,
 * which also cancels the per-command-buffer work (the render pass preamble, the pipeline
 * bind, the viewport) that the compound kinds need but do not measure.  Both numbers are
 * printed: per_cb_ns is what one command-buffer lifecycle costs, per_cmd_ns is what one
 * command of that kind costs on top of it.
 *
 * Each measurement takes the median of CCB_REPEATS cycles, so one unlucky run cannot set the
 * number.  RSS is read before and after each kind, because recording allocates
 * command-stream memory; a per-call allocation shows up as a slope over the cycles.
 *
 * Nothing here is submitted, so nothing here is a correctness claim about the GPU: the shapes
 * are legal (the validation layer, run separately, is what says that - and it caught four
 * defects before this measured anything: a secondary begun without pInheritanceInfo,
 * vkEndCommandBuffer inside an active render pass, a draw whose fragment shader reads a push
 * constant that was never set, and the iteration-count artefact above, which no layer can
 * see).
 *
 *   CCB_ITERS=<n>    commands of the kind per measurement (default 2000)
 *   CCB_PER_CB=<n>   commands per command buffer (default 20)
 *   CCB_REPEATS=<n>  cycles per measurement (default 7)
 *   CCB_KIND=<name>  run one kind instead of the table
 *   CCB_SEC=0|1     1 records the commands into CCB_PER_CB secondary command buffers and has
 *                   the primary only execute them, one per counted command; the timed region is
 *                   then the row of vkCmdExecuteCommands, which is where a secondary's autotune
 *                   batch is handed over to the primary (candidate 0091).  CCB_PER_CB <= 64.
 *   CCB_SEC_BODY=n  render passes each of those secondaries holds, independent of CCB_PER_CB
 *                   (default 4)
 *
 * Output is one line per kind:
 *   kind=<name> per_cmd_ns median= p5= p95= per_cb_ns= calls_per_iter= rss_kib=
 * plus a final RESULT line.  calls_per_iter says how many Vulkan calls one iteration of
 * the kind issues, so a compound kind cannot be misread as a single call.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include "a740-cmd-cost-comp-spv.h"
#include "a740-cmd-cost-frag-spv.h"
#include "a740-cmd-cost-vert-spv.h"

#define CHECK(x)                                                          \
   do {                                                                   \
      VkResult r_ = (x);                                                  \
      if (r_ != VK_SUCCESS) {                                             \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x, \
                 (int) r_);                                               \
         exit(1);                                                         \
      }                                                                   \
   } while (0)

#define W 64u
#define H 64u

/* The two full-HD render-pass kinds exist for the framebuffer a dynamic render pass
 * synthesises: the driver searches tile widths up to the framebuffer width for it on every
 * vkCmdBeginRendering, so a 64x64 area would not exercise that search at all. */
#define BW 1920u
#define BH 1080u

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

/* Current resident set in KiB, from /proc/self/statm (field 2, in pages). */
static long
rss_kib(void)
{
   FILE *f = fopen("/proc/self/statm", "r");
   if (!f)
      return -1;
   long total = 0, resident = 0;
   if (fscanf(f, "%ld %ld", &total, &resident) != 2)
      resident = -1;
   fclose(f);
   return resident < 0 ? -1 : resident * (sysconf(_SC_PAGESIZE) / 1024);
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

struct Img {
   VkImage img;
   VkDeviceMemory mem;
   VkImageView view;
};

static void
create_image_sized(struct Img *out, VkFormat fmt, VkImageUsageFlags usage, uint32_t w,
                   uint32_t h)
{
   memset(out, 0, sizeof(*out));
   CHECK(vkCreateImage(device,
                       &(VkImageCreateInfo){
                          .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                          .imageType = VK_IMAGE_TYPE_2D,
                          .format = fmt,
                          .extent = { w, h, 1 },
                          .mipLevels = 1,
                          .arrayLayers = 1,
                          .samples = VK_SAMPLE_COUNT_1_BIT,
                          .tiling = VK_IMAGE_TILING_OPTIMAL,
                          .usage = usage,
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

   if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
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
}

static void
create_image(struct Img *out, VkFormat fmt, VkImageUsageFlags usage)
{
   create_image_sized(out, fmt, usage, W, H);
}

struct Buf {
   VkBuffer buf;
   VkDeviceMemory mem;
};

static void
create_buffer(struct Buf *out, VkDeviceSize size, VkBufferUsageFlags usage)
{
   memset(out, 0, sizeof(*out));
   CHECK(vkCreateBuffer(device,
                        &(VkBufferCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                           .size = size,
                           .usage = usage,
                           .sharingMode = VK_SHARING_MODE_EXCLUSIVE },
                        NULL, &out->buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(device, out->buf, &req);
   CHECK(vkAllocateMemory(device,
                          &(VkMemoryAllocateInfo){
                             .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                             .allocationSize = req.size,
                             .memoryTypeIndex = dev_mem_type },
                          NULL, &out->mem));
   CHECK(vkBindBufferMemory(device, out->buf, out->mem, 0));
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

/* The state the recorded commands work against. */
static VkRenderPass rp, rp_big;
static VkFramebuffer fb, fb_big;

/* The instance is created at API 1.1 so every kind but the dynamic one runs exactly as it
 * did before this kind was added, which is what keeps the older numbers comparable; the
 * dynamic render pass is therefore reached through its extension entry points. */
static PFN_vkCmdBeginRenderingKHR cmd_begin_rendering;
static PFN_vkCmdEndRenderingKHR cmd_end_rendering;
static VkDescriptorSetLayout gfx_dsl, comp_dsl;
static VkPipelineLayout gfx_pl, comp_pl;
static VkPipeline pipe_a, pipe_b, pipe_comp;
static VkDescriptorPool desc_pool;
static VkDescriptorSet set0, set1, set_comp;
static struct Img img_attach, img_barrier, img_big;
static struct Buf buf_src, buf_dst, buf_storage;
static uint32_t push_seed;
static VkCommandPool pool;
static VkCommandBuffer secondary;

/* CCB_SEC=1: the kind's commands are recorded into SEC_MAX secondary command buffers and the
 * primary only executes them, one per counted command, so the timed region is a row of
 * vkCmdExecuteCommands - the call through which a secondary's autotune batch reaches the
 * primary (candidate 0091).  Unlike the `secondary` above, these carry no
 * VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT and do contain render passes: a flagged
 * secondary is refused by the autotuner and a pass-free secondary has no entries to hand over,
 * so either would measure an empty path.  Each one is executed exactly once per cycle, which is
 * what a client does and what keeps the one-shot status of a command buffer intact.
 *
 * CCB_SEC_BODY is the passes each secondary holds; it is deliberately independent of CCB_PER_CB,
 * so a per_cmd_ns row reads as "one secondary handed over" and not as "one secondary handed over,
 * with its content growing alongside the count".
 */
#define SEC_MAX 64
static VkCommandBuffer sec_arr[SEC_MAX];
static int sec_mode;
static uint32_t sec_body = 4;

/* A kind whose commands have to be recorded inside a render pass. */
static bool
kind_in_renderpass(const char *kind)
{
   return strcmp(kind, "draw") == 0 || strcmp(kind, "draw_bind_pipeline") == 0 ||
          strcmp(kind, "set_viewport") == 0 || strcmp(kind, "push_constants") == 0 ||
          strcmp(kind, "bind_desc_set") == 0;
}

/* How many Vulkan calls one iteration of the kind issues.  The marginal cost is per
 * iteration; this says what an iteration is, so a number cannot be read as "one draw"
 * where it is a bind and a draw.
 */
static uint32_t
kind_calls_per_iter(const char *kind)
{
   if (strcmp(kind, "draw_bind_pipeline") == 0 || strcmp(kind, "set_viewport") == 0 ||
       strcmp(kind, "push_constants") == 0 || strcmp(kind, "bind_desc_set") == 0)
      return 2;
   if (strcmp(kind, "dispatch") == 0)
      return 3;
   if (strcmp(kind, "renderpass") == 0 || strcmp(kind, "renderpass_big") == 0 ||
       strcmp(kind, "renderpass_dynamic") == 0)
      return 2;
   if (strcmp(kind, "renderpass_draws") == 0)
      return 11;
   if (strcmp(kind, "nothing") == 0)
      return 0;
   return 1;
}

static void
make_renderpass_sized(struct Img *img, uint32_t w, uint32_t h, VkRenderPass *rp_out,
                      VkFramebuffer *fb_out)
{
   const VkAttachmentDescription att = {
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   const VkAttachmentReference ref = { .attachment = 0,
                                       .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   CHECK(vkCreateRenderPass(device,
                            &(VkRenderPassCreateInfo){
                               .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                               .attachmentCount = 1,
                               .pAttachments = &att,
                               .subpassCount = 1,
                               .pSubpasses =
                                  &(VkSubpassDescription){
                                     .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                     .colorAttachmentCount = 1,
                                     .pColorAttachments = &ref } },
                            NULL, rp_out));
   CHECK(vkCreateFramebuffer(device,
                             &(VkFramebufferCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                .renderPass = rp,
                                .attachmentCount = 1,
                                .pAttachments = &img->view,
                                .width = w,
                                .height = h,
                                .layers = 1 },
                             NULL, fb_out));
}

static void
make_renderpass(void)
{
   make_renderpass_sized(&img_attach, W, H, &rp, &fb);
}

static void
make_layouts(void)
{
   CHECK(vkCreateDescriptorSetLayout(device,
                                     &(VkDescriptorSetLayoutCreateInfo){
                                        .sType =
                                           VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                        .bindingCount = 1,
                                        .pBindings =
                                           &(VkDescriptorSetLayoutBinding){
                                              .binding = 0,
                                              .descriptorType =
                                                 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                              .descriptorCount = 1,
                                              .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT } },
                                     NULL, &gfx_dsl));

   CHECK(vkCreatePipelineLayout(device,
                                &(VkPipelineLayoutCreateInfo){
                                   .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                   .setLayoutCount = 1,
                                   .pSetLayouts = &gfx_dsl,
                                   .pushConstantRangeCount = 1,
                                   .pPushConstantRanges =
                                      &(VkPushConstantRange){
                                         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
                                         .offset = 0,
                                         .size = 4 } },
                                NULL, &gfx_pl));

   CHECK(vkCreateDescriptorSetLayout(device,
                                     &(VkDescriptorSetLayoutCreateInfo){
                                        .sType =
                                           VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                        .bindingCount = 1,
                                        .pBindings =
                                           &(VkDescriptorSetLayoutBinding){
                                              .binding = 0,
                                              .descriptorType =
                                                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                              .descriptorCount = 1,
                                              .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT } },
                                     NULL, &comp_dsl));
   CHECK(vkCreatePipelineLayout(device,
                                &(VkPipelineLayoutCreateInfo){
                                   .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                   .setLayoutCount = 1,
                                   .pSetLayouts = &comp_dsl },
                                NULL, &comp_pl));

   /* Two sets of the graphics layout, so a bind can alternate between live sets. */
   CHECK(vkCreateDescriptorPool(device,
                                &(VkDescriptorPoolCreateInfo){
                                   .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                   .maxSets = 4,
                                   .poolSizeCount = 1,
                                   .pPoolSizes =
                                      &(VkDescriptorPoolSize){
                                         .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                         .descriptorCount = 2 } },
                                NULL, &desc_pool));

   const VkDescriptorSetLayout gfx_sets[2] = { gfx_dsl, gfx_dsl };
   VkDescriptorSet gfx_allocated[2];
   CHECK(vkAllocateDescriptorSets(device,
                                  &(VkDescriptorSetAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                     .descriptorPool = desc_pool,
                                     .descriptorSetCount = 2,
                                     .pSetLayouts = gfx_sets },
                                  gfx_allocated));
   set0 = gfx_allocated[0];
   set1 = gfx_allocated[1];

   const VkDescriptorBufferInfo bi = { .buffer = buf_src.buf, .offset = 0, .range = 256 };
   for (uint32_t i = 0; i < 2; i++) {
      const VkDescriptorSet s = i ? set1 : set0;
      vkUpdateDescriptorSets(device, 1,
                             &(VkWriteDescriptorSet){
                                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = s,
                                .dstBinding = 0,
                                .descriptorCount = 1,
                                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                .pBufferInfo = &bi },
                             0, NULL);
   }

   /* One compute set over the storage buffer.  It needs its own pool because the
    * graphics pool above carries only uniform-buffer sizes.
    */
   VkDescriptorPool comp_pool;
   CHECK(vkCreateDescriptorPool(device,
                                &(VkDescriptorPoolCreateInfo){
                                   .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                   .maxSets = 1,
                                   .poolSizeCount = 1,
                                   .pPoolSizes =
                                      &(VkDescriptorPoolSize){
                                         .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                         .descriptorCount = 1 } },
                                NULL, &comp_pool));
   CHECK(vkAllocateDescriptorSets(device,
                                  &(VkDescriptorSetAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                     .descriptorPool = comp_pool,
                                     .descriptorSetCount = 1,
                                     .pSetLayouts = &comp_dsl },
                                  &set_comp));
   const VkDescriptorBufferInfo si = { .buffer = buf_storage.buf, .offset = 0, .range = 256 };
   vkUpdateDescriptorSets(device, 1,
                          &(VkWriteDescriptorSet){
                             .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                             .dstSet = set_comp,
                             .dstBinding = 0,
                             .descriptorCount = 1,
                             .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                             .pBufferInfo = &si },
                          0, NULL);
}

/* Two graphics pipelines that differ in one rasterizer field, so a "switch pipeline"
 * kind switches between two real PSOs rather than re-binding one.
 */
static void
make_pipelines(void)
{
   const VkShaderModule vs = create_module(a740_cmd_cost_vert_spv,
                                           sizeof(a740_cmd_cost_vert_spv) / sizeof(uint32_t));
   const VkShaderModule fs = create_module(a740_cmd_cost_frag_spv,
                                           sizeof(a740_cmd_cost_frag_spv) / sizeof(uint32_t));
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
   const VkPipelineViewportStateCreateInfo vps = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1,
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
   const VkPipelineColorBlendAttachmentState cba = {
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   const VkPipelineColorBlendStateCreateInfo cbs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &cba,
   };
   const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   const VkPipelineDynamicStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dyn,
   };

   for (uint32_t i = 0; i < 2; i++) {
      VkPipelineRasterizationStateCreateInfo r = rs;
      r.depthBiasConstantFactor = (float) i;
      VkPipeline *out = i ? &pipe_b : &pipe_a;
      CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1,
                                      &(VkGraphicsPipelineCreateInfo){
                                         .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                         .stageCount = 2,
                                         .pStages = stages,
                                         .pVertexInputState = &vis,
                                         .pInputAssemblyState = &ias,
                                         .pViewportState = &vps,
                                         .pRasterizationState = &r,
                                         .pMultisampleState = &ms,
                                         .pColorBlendState = &cbs,
                                         .pDynamicState = &ds,
                                         .layout = gfx_pl,
                                         .renderPass = rp,
                                         .subpass = 0 },
                                      NULL, out));
   }

   const VkShaderModule cs = create_module(a740_cmd_cost_comp_spv,
                                           sizeof(a740_cmd_cost_comp_spv) / sizeof(uint32_t));
   CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1,
                                  &(VkComputePipelineCreateInfo){
                                     .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                     .stage = {
                                        .sType =
                                           VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                        .module = cs,
                                        .pName = "main",
                                     },
                                     .layout = comp_pl },
                                  NULL, &pipe_comp));

   vkDestroyShaderModule(device, vs, NULL);
   vkDestroyShaderModule(device, fs, NULL);
   vkDestroyShaderModule(device, cs, NULL);
}

/* One secondary with a single copy, recorded once and executed many times: it carries
 * SIMULTANEOUS_USE so repeated execution is legal.
 */
static void
make_secondary(void)
{
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
                                     .commandBufferCount = 1 },
                                  &secondary));

   /* A secondary needs pInheritanceInfo even when it inherits nothing: the layer calls it
    * out (VUID-vkBeginCommandBuffer-commandBuffer-00051), and the driver is the component
    * that would otherwise have to guess which state carries across the boundary.
    */
   const VkCommandBufferInheritanceInfo inherit = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
      .renderPass = VK_NULL_HANDLE,
      .subpass = 0,
      .framebuffer = VK_NULL_HANDLE,
   };
   CHECK(vkBeginCommandBuffer(secondary,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                 .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT,
                                 .pInheritanceInfo = &inherit }));
   vkCmdCopyBuffer(secondary, buf_src.buf, buf_dst.buf, 1,
                   &(VkBufferCopy){ .size = 64 });
   CHECK(vkEndCommandBuffer(secondary));

   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
                                     .commandBufferCount = SEC_MAX },
                                  sec_arr));
}

/* One command-buffer lifecycle: begin, the kind's preamble, `per_cb` commands of the kind,
 * end.  Nothing is submitted.  Returns the elapsed ns of the whole lifecycle.
 */
/* The render pass the draw kinds are recorded inside.  Recorded before the timed region,
 * so a kind's per-command number never includes opening the pass.
 */
static void
record_preamble(VkCommandBuffer cb)
{
      vkCmdBeginRenderPass(cb,
                           &(VkRenderPassBeginInfo){
                              .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                              .renderPass = rp,
                              .framebuffer = fb,
                              .renderArea = { { 0, 0 }, { W, H } } },
                           VK_SUBPASS_CONTENTS_INLINE);
      const VkViewport vp = { .width = W, .height = H, .maxDepth = 1.0f };
      const VkRect2D sc = { .extent = { W, H } };
      vkCmdSetViewport(cb, 0, 1, &vp);
      vkCmdSetScissor(cb, 0, 1, &sc);
      vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_a);
      vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_pl, 0, 1, &set0, 0,
                              NULL);
      /* The fragment shader reads a push constant statically, so a command buffer that
       * draws with it has to have set one (VUID-vkCmdDraw-maintenance4-08602).
       */
      push_seed = 0;
      vkCmdPushConstants(cb, gfx_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &push_seed);
}

/* The kind's per_cb commands, into the command buffer the caller names: the primary, or the
 * secondary when CCB_SEC is set (see record_cb).
 */
static void
record_body(VkCommandBuffer cb, const char *kind, uint32_t per_cb)
{
   if (strcmp(kind, "nothing") == 0) {
      /* the floor: a command buffer that records no commands at all */
   } else if (strcmp(kind, "draw") == 0) {
      for (uint32_t i = 0; i < per_cb; i++)
         vkCmdDraw(cb, 3, 1, 0, 0);
   } else if (strcmp(kind, "draw_bind_pipeline") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, i & 1 ? pipe_b : pipe_a);
         vkCmdDraw(cb, 3, 1, 0, 0);
      }
   } else if (strcmp(kind, "set_viewport") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         const VkViewport vp = { .width = W, .height = H, .maxDepth = 1.0f,
                                 .x = (float) (i % 4) };
         vkCmdSetViewport(cb, 0, 1, &vp);
         vkCmdDraw(cb, 3, 1, 0, 0);
      }
   } else if (strcmp(kind, "push_constants") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         push_seed = i;
         vkCmdPushConstants(cb, gfx_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &push_seed);
         vkCmdDraw(cb, 3, 1, 0, 0);
      }
   } else if (strcmp(kind, "bind_desc_set") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_pl, 0, 1,
                                 i & 1 ? &set1 : &set0, 0, NULL);
         vkCmdDraw(cb, 3, 1, 0, 0);
      }
   } else if (strcmp(kind, "barrier_memory") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1,
                              &(VkMemoryBarrier){
                                 .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                 .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_SHADER_READ_BIT },
                              0, NULL, 0, NULL);
      }
   } else if (strcmp(kind, "barrier_image") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         /* old == new is not a layout transition; it is the visibility barrier an
          * application emits between two passes that touch the same image.  The image
          * sits in GENERAL from the preamble in main(), so repeating this is legal.
          */
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1,
                              &(VkImageMemoryBarrier){
                                 .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                 .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
                                 .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                                 .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                 .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .image = img_barrier.img,
                                 .subresourceRange = {
                                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                    .levelCount = 1,
                                    .layerCount = 1,
                                 } });
      }
   } else if (strcmp(kind, "barrier_buffer") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 1,
                              &(VkBufferMemoryBarrier){
                                 .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                                 .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                 .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                 .buffer = buf_src.buf,
                                 .offset = 0,
                                 .size = 64 },
                              0, NULL);
      }
   } else if (strcmp(kind, "copy_buffer") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdCopyBuffer(cb, buf_src.buf, buf_dst.buf, 1,
                         &(VkBufferCopy){ .size = 64 });
      }
   } else if (strcmp(kind, "clear_color_image") == 0) {
      const VkClearColorValue c = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } };
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdClearColorImage(cb, img_barrier.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1,
                              &(VkImageSubresourceRange){
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              });
      }
   } else if (strcmp(kind, "renderpass") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdBeginRenderPass(cb,
                              &(VkRenderPassBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                 .renderPass = rp,
                                 .framebuffer = fb,
                                 .renderArea = { { 0, 0 }, { W, H } } },
                              VK_SUBPASS_CONTENTS_INLINE);
         vkCmdEndRenderPass(cb);
      }
   } else if (strcmp(kind, "renderpass_draws") == 0) {
      /* A pass that records draws.  The render-mode estimator is not consulted for a
       * draw-free pass (patch 0073), so this is the only kind that prices a whole
       * autotune pass cycle - the renderpass key, the history lookup, the mode answer -
       * at no clock.  BeginRenderPass resets the dynamic state, so the state a draw
       * needs is recorded inside the pass and inside the timed region; the per-iteration
       * cost is a fixed baseline a diagnostic's delta sits on top of.
       */
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdBeginRenderPass(cb,
                              &(VkRenderPassBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                 .renderPass = rp,
                                 .framebuffer = fb,
                                 .renderArea = { { 0, 0 }, { W, H } } },
                              VK_SUBPASS_CONTENTS_INLINE);
         const VkViewport vp = { .width = W, .height = H, .maxDepth = 1.0f };
         const VkRect2D sc = { .extent = { W, H } };
         vkCmdSetViewport(cb, 0, 1, &vp);
         vkCmdSetScissor(cb, 0, 1, &sc);
         vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_a);
         vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_pl, 0, 1, &set0, 0,
                                 NULL);
         push_seed = 0;
         vkCmdPushConstants(cb, gfx_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &push_seed);
         for (uint32_t d = 0; d < 4; d++)
            vkCmdDraw(cb, 3, 1, 0, 0);
         vkCmdEndRenderPass(cb);
      }
   } else if (strcmp(kind, "renderpass_big") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdBeginRenderPass(cb,
                              &(VkRenderPassBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                 .renderPass = rp_big,
                                 .framebuffer = fb_big,
                                 .renderArea = { { 0, 0 }, { BW, BH } } },
                              VK_SUBPASS_CONTENTS_INLINE);
         vkCmdEndRenderPass(cb);
      }
   } else if (strcmp(kind, "renderpass_dynamic") == 0) {
      if (!cmd_begin_rendering || !cmd_end_rendering) {
         fprintf(stderr, "VK_KHR_dynamic_rendering not available\n");
         exit(77);
      }
      const VkRenderingAttachmentInfoKHR att = {
         .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR,
         .imageView = img_big.view,
         .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      };
      for (uint32_t i = 0; i < per_cb; i++) {
         cmd_begin_rendering(cb,
                             &(VkRenderingInfoKHR){
                                .sType = VK_STRUCTURE_TYPE_RENDERING_INFO_KHR,
                                .renderArea = { { 0, 0 }, { BW, BH } },
                                .layerCount = 1,
                                .colorAttachmentCount = 1,
                                .pColorAttachments = &att });
         cmd_end_rendering(cb);
      }
   } else if (strcmp(kind, "execute_commands") == 0) {
      for (uint32_t i = 0; i < per_cb; i++)
         vkCmdExecuteCommands(cb, 1, &secondary);
   } else if (strcmp(kind, "dispatch") == 0) {
      for (uint32_t i = 0; i < per_cb; i++) {
         vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_comp);
         vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, comp_pl, 0, 1,
                                 &set_comp, 0, NULL);
         vkCmdDispatch(cb, 1, 1, 1);
      }
   } else {
      fprintf(stderr, "unknown kind %s\n", kind);
      exit(1);
   }
}

static uint64_t
record_cb(const char *kind, uint32_t per_cb)
{
   static VkCommandBuffer cb;
   if (!cb) {
      CHECK(vkAllocateCommandBuffers(device,
                                     &(VkCommandBufferAllocateInfo){
                                        .sType =
                                           VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                        .commandPool = pool,
                                        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                        .commandBufferCount = 1 },
                                     &cb));
   } else {
      CHECK(vkResetCommandBuffer(cb, 0));
   }

   CHECK(vkBeginCommandBuffer(cb,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));

   const bool in_rp = kind_in_renderpass(kind);

   /* CCB_SEC=1: record the commands in a secondary and let the primary only execute it.
   *
   * Why this arm exists: the hand-over of a secondary's autotune batch to the primary (candidate
   * 0091) runs inside tu_CmdExecuteCommands, so the record-side price of it is a cost of the
   * execute call and not of the commands.  Nothing here is ever submitted, so the submit-side half
   * - on_submit walking the adopted list and giving those batches the fence - is outside what this
   * bench can measure and is not priced here.
   *
   * This secondary carries no VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT and does hold a render
   * pass: a flagged secondary is refused by the autotuner, and a pass-free secondary has no entries
   * to hand over, so either would measure an empty path.
   */
   if (sec_mode) {
      for (uint32_t s = 0; s < per_cb; s++) {
         CHECK(vkResetCommandBuffer(sec_arr[s], 0));

         /* A secondary needs pInheritanceInfo even when it inherits nothing
          * (VUID-vkBeginCommandBuffer-commandBuffer-00051).
          */
         CHECK(vkBeginCommandBuffer(sec_arr[s],
                                    &(VkCommandBufferBeginInfo){
                                       .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .pInheritanceInfo =
                                          &(VkCommandBufferInheritanceInfo){
                                             .sType =
                                                VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO,
                                             .renderPass = VK_NULL_HANDLE,
                                             .subpass = 0,
                                             .framebuffer = VK_NULL_HANDLE } }));

         if (in_rp)
            record_preamble(sec_arr[s]);
         record_body(sec_arr[s], kind, sec_body);

         /* A pass opened in the secondary has to close there, before its end; outside the
          * timed region below, the same placement the direct arm uses.
          */
         if (in_rp)
            vkCmdEndRenderPass(sec_arr[s]);
         CHECK(vkEndCommandBuffer(sec_arr[s]));
      }
   } else if (in_rp) {
      record_preamble(cb);
   }

   const uint64_t t0 = now_ns();

   if (sec_mode) {
      for (uint32_t i = 0; i < per_cb; i++)
         vkCmdExecuteCommands(cb, 1, &sec_arr[i]);
   } else {
      record_body(cb, kind, per_cb);
   }

   const uint64_t t1 = now_ns();

   /* Close the render pass after the stopwatch: the measured region is inside it, and
    * vkEndCommandBuffer must not be issued inside an active render pass
    * (VUID-vkEndCommandBuffer-commandBuffer-00060).  In sec_mode the pass was opened in the
    * secondary and closed there.
    */
   if (in_rp && !sec_mode)
      vkCmdEndRenderPass(cb);

   CHECK(vkEndCommandBuffer(cb));
   return t1 - t0;
}

/* Fill out[] with the ns of one command-buffer lifecycle per repeat, for the kind
 * recording `per_cb` commands.  Nothing is sorted here: the caller pairs the samples with
 * the zero-command samples by repeat index, so the distribution it reports is the
 * difference and not a difference of two orderings.
 */
static void
measure(const char *kind, uint32_t per_cb, uint32_t repeats, double *out)
{
   for (uint32_t r = 0; r < repeats; r++)
      out[r] = (double) record_cb(kind, per_cb);
}

int
main(void)
{
   const uint32_t total =
      (uint32_t) (getenv("CCB_ITERS") ? atoi(getenv("CCB_ITERS")) : 2000);
   const uint32_t per_cb =
      (uint32_t) (getenv("CCB_PER_CB") ? atoi(getenv("CCB_PER_CB")) : 20);
   const uint32_t repeats =
      (uint32_t) (getenv("CCB_REPEATS") ? atoi(getenv("CCB_REPEATS")) : 7);
   const uint32_t lifecycles = total / per_cb ? total / per_cb : 1;
   const char *only = getenv("CCB_KIND");
   sec_mode = getenv("CCB_SEC") ? atoi(getenv("CCB_SEC")) : 0;
   sec_body = (uint32_t) (getenv("CCB_SEC_BODY") ? atoi(getenv("CCB_SEC_BODY")) : 4);
   if (per_cb > SEC_MAX) {
      fprintf(stderr, "CCB_PER_CB must stay <= %d with CCB_SEC=1\n", SEC_MAX);
      return 1;
   }

   static const char *kinds[] = { "nothing",           "draw",
                                  "draw_bind_pipeline", "set_viewport",
                                  "push_constants",    "bind_desc_set",
                                  "barrier_memory",    "barrier_buffer",
                                  "barrier_image",     "copy_buffer",
                                  "clear_color_image", "renderpass",
                                  "renderpass_draws", "renderpass_big",  "renderpass_dynamic",
                                  "execute_commands",  "dispatch" };
   const uint32_t nkinds = sizeof(kinds) / sizeof(kinds[0]);

   const VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-cmd-cost-bench",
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
      if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
          (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
         qfamily = i;
         break;
      }
   }
   const float prio = 1.0f;
   const char *dev_exts[] = { "VK_KHR_dynamic_rendering" };
   const VkPhysicalDeviceDynamicRenderingFeaturesKHR dyn_feat = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR,
      .dynamicRendering = VK_TRUE,
   };
   CHECK(vkCreateDevice(phys,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .pNext = &dyn_feat,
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
   cmd_begin_rendering =
      (PFN_vkCmdBeginRenderingKHR)vkGetDeviceProcAddr(device, "vkCmdBeginRenderingKHR");
   cmd_end_rendering =
      (PFN_vkCmdEndRenderingKHR)vkGetDeviceProcAddr(device, "vkCmdEndRenderingKHR");

   dev_mem_type = find_mem_type(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

   create_image(&img_attach, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
   create_image(&img_barrier, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
   create_buffer(&buf_src, 4096,
                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
   create_buffer(&buf_dst, 4096, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   create_buffer(&buf_storage, 4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

   create_image_sized(&img_big, VK_FORMAT_R8G8B8A8_UNORM,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, BW, BH);

   make_renderpass();
   make_renderpass_sized(&img_big, BW, BH, &rp_big, &fb_big);
   make_layouts();
   make_pipelines();

   CHECK(vkCreateCommandPool(device,
                             &(VkCommandPoolCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                /* The cycles reuse one command buffer, so the pool has to
                                 * allow it (VUID-vkResetCommandBuffer-commandBuffer-00046).
                                 * That is also the pattern an application uses when it
                                 * records a frame into a reused buffer, so per_cb_ns below
                                 * is the reset-and-begin path, not a fresh allocation.
                                 */
                                .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                .queueFamilyIndex = qfamily },
                             NULL, &pool));
   make_secondary();

   /* Move the barrier image to GENERAL once, so the kinds that use it as a
    * non-transition target are legal from their first iteration.
    */
   VkCommandBuffer setup;
   CHECK(vkAllocateCommandBuffers(device,
                                  &(VkCommandBufferAllocateInfo){
                                     .sType =
                                        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                     .commandPool = pool,
                                     .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                     .commandBufferCount = 1 },
                                  &setup));
   CHECK(vkBeginCommandBuffer(setup,
                              &(VkCommandBufferBeginInfo){
                                 .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }));
   vkCmdPipelineBarrier(setup, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                        &(VkImageMemoryBarrier){
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = 0,
                           .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                           .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = img_barrier.img,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = 1,
                           } });
   CHECK(vkEndCommandBuffer(setup));
   CHECK(vkQueueSubmit(queue, 1,
                       &(VkSubmitInfo){
                          .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &setup },
                       VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   printf("device=%s cmds=%u per_cb=%u lifecycles=%u repeats=%u sec=%d sec_body=%u\n",
          props.deviceName, total, per_cb, lifecycles, repeats, sec_mode, sec_body);

   uint32_t ran = 0;
   for (uint32_t k = 0; k < nkinds; k++) {
      const char *kind = kinds[k];
      if (only && strcmp(only, kind))
         continue;
      ran++;

      const long rss0 = rss_kib();

      /* Two passes over the same number of lifecycles: the kind with K commands and the
       * kind with none.  Their difference, repeat by repeat, is the driver's work for
       * those commands; the zero-command number is the per-command-buffer cost both pay.
       */
      double *zero = calloc(repeats, sizeof(*zero));
      double *diff = calloc(repeats, sizeof(*diff));
      if (!zero || !diff)
         return 1;

      measure(kind, 0, repeats, zero);
      measure(kind, per_cb, repeats, diff);

      double cb_only_median;
      {
         double *z = malloc(repeats * sizeof(*z));
         memcpy(z, zero, repeats * sizeof(*z));
         qsort(z, repeats, sizeof(*z), cmp_double);
         cb_only_median = percentile_d(z, repeats, 50);
         free(z);
      }
      for (uint32_t r = 0; r < repeats; r++)
         diff[r] = (diff[r] - zero[r]) / (double) per_cb;
      qsort(diff, repeats, sizeof(*diff), cmp_double);

      const long rss1 = rss_kib();

      printf("kind=%-19s per_cmd_ns median=%.1f p5=%.1f p95=%.1f per_cb_ns=%.1f calls_per_iter=%u rss_kib=%+ld\n",
             kind, percentile_d(diff, repeats, 50), percentile_d(diff, repeats, 5),
             percentile_d(diff, repeats, 95), cb_only_median,
             kind_calls_per_iter(kind), rss1 - rss0);

      free(zero);
      free(diff);
   }

   printf("RESULT: %s\n", ran ? "OK" : "NO KINDS RAN");
   return 0;
}
