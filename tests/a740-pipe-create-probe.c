/*
 * What one graphics pipeline costs the CPU to create and to destroy, A740.
 *
 * Pipeline creation is the driver path that allocates a GEM object per object it creates.
 * Patch 0087 packs the `CP_SET_DRAW_STATE` block a bind emits, and the builder builds it
 * through a grow-mode command stream: that stream allocates a buffer object and binds it
 * into the GPU page table, for bytes the builder then copies into host memory and the
 * object is finished again.  `scripts/bo-census.sh` counts it (the kind is named
 * `pipeline_draw_state_block`), and one object of that class costs 28.5 us on this kernel,
 85% of it the VM bind (`results/bo-cache-census.log` sec. 3).  Pipeline-heavy clients - a
 * translation layer streaming PSOs, a shader-object title - pay that per pipeline.
 *
 * The probe creates PC_PIPELINES distinct pipelines per cycle from the same two shader
 * modules.  Keeping the modules fixed is what makes the number readable: the driver
 * compiles a shader once per program, so from the second cycle on the shader binary is a
 * hit and what is left is the per-pipeline work.  PC_FRESH_CACHE=1 turns that off and
 * prices a cold creation instead.
 *
 * Pipelines are made distinct by blend factors and a depth bias, which change real
 * registers (the blend state and RB_DEPTH_CNTL) and therefore the pipeline key, so the
 * driver cannot merge them.
 *
 * Output is one line per phase in the same shape as tests/a740-cmd-cost-bench.c, which is
 * what lets scripts/run-cmd-cost-ab.sh drive an A/B of this probe (BENCH=..., CCB_REPEATS
 * is read as a fallback for PC_REPEATS):
 *
 *   kind=pipeline_create  per_cmd_ns = one vkCreateGraphicsPipelines of one pipeline
 *   kind=pipeline_destroy per_cmd_ns = one vkDestroyPipeline
 *   per_cb_ns = that phase's median, repeated so a reader sees one number per line
 *   calls_per_iter = 1, rss_kib = RSS change across the phase's cycles
 *
 *   PC_PIPELINES=<n>    pipelines per cycle (default 16)
 *   PC_REPEATS=<n>      cycles (default 9)
 *   PC_FRESH_CACHE=1    a new VkPipelineCache per cycle, so nothing is a cache hit
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include "a740-cmd-cost-frag-spv.h"
#include "a740-cmd-cost-vert-spv.h"

#define CHECK(x)                                                           \
   do {                                                                    \
      VkResult r_ = (x);                                                   \
      if (r_ != VK_SUCCESS) {                                              \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x, \
                 (int)r_);                                                 \
         exit(1);                                                          \
      }                                                                    \
   } while (0)

static VkInstance instance;
static VkDevice device;
static VkRenderPass rp;
static VkPipelineLayout gfx_pl;
static VkShaderModule vs, fs;
static VkPipeline *pipes;
static uint32_t n_pipes;
static uint32_t repeats;

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int
cmp_double(const void *a, const void *b)
{
   double x = *(const double *)a, y = *(const double *)b;
   return (x > y) - (x < y);
}

static double
percentile_d(double *sorted, uint32_t n, uint32_t pct)
{
   if (!n)
      return 0.0;
   return sorted[(uint64_t)(n - 1) * pct / 100u];
}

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

static VkShaderModule
create_module(const uint32_t *spv, uint32_t dwords)
{
   VkShaderModule m;
   CHECK(vkCreateShaderModule(device,
                              &(VkShaderModuleCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                 .codeSize = dwords * sizeof(uint32_t),
                                 .pCode = spv },
                              NULL, &m));
   return m;
}

/* One pipeline.  `i` selects blend factors and a depth bias, so every pipeline in a
 * cycle is a different object with different register state.
 */
static const VkBlendFactor factors[] = {
   VK_BLEND_FACTOR_ZERO,
   VK_BLEND_FACTOR_ONE,
   VK_BLEND_FACTOR_SRC_COLOR,
   VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
   VK_BLEND_FACTOR_DST_COLOR,
   VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
};

static VkPipeline
make_pipeline(uint32_t i, VkPipelineCache cache)
{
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
   VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f,
      .depthBiasConstantFactor = (float)(i % 8u),
   };
   const VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
   };
   const VkPipelineDepthStencilStateCreateInfo dss = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
   };
   VkPipelineColorBlendAttachmentState cba = {
      .blendEnable = VK_TRUE,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
   };
   const uint32_t fi = i % (uint32_t)(sizeof(factors) / sizeof(factors[0]));
   cba.srcColorBlendFactor = factors[fi];
   cba.dstColorBlendFactor = factors[(fi + 1 + (i / 6u) % 5u) % (uint32_t)(sizeof(factors) / sizeof(factors[0]))];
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

   VkPipeline pipe;
   CHECK(vkCreateGraphicsPipelines(device, cache, 1,
                                   &(VkGraphicsPipelineCreateInfo){
                                      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                      .stageCount = 2,
                                      .pStages = stages,
                                      .pVertexInputState = &vis,
                                      .pInputAssemblyState = &ias,
                                      .pTessellationState = NULL,
                                      .pViewportState = &vps,
                                      .pRasterizationState = &rs,
                                      .pMultisampleState = &ms,
                                      .pDepthStencilState = &dss,
                                      .pColorBlendState = &cbs,
                                      .pDynamicState = &ds,
                                      .layout = gfx_pl,
                                      .renderPass = rp,
                                      .subpass = 0 },
                                   NULL, &pipe));
   return pipe;
}

static void
report(const char *kind, double *v, long rss)
{
   qsort(v, repeats, sizeof(*v), cmp_double);
   printf("kind=%-19s per_cmd_ns median=%.1f p5=%.1f p95=%.1f per_cb_ns=%.1f calls_per_iter=1 rss_kib=%+ld\n",
          kind, percentile_d(v, repeats, 50), percentile_d(v, repeats, 5),
          percentile_d(v, repeats, 95), percentile_d(v, repeats, 50), rss);
}

int
main(void)
{
   const char *e;
   n_pipes = (e = getenv("PC_PIPELINES")) ? (uint32_t)atoi(e) : 16u;
   if (!n_pipes)
      n_pipes = 1;
   repeats = (e = getenv("PC_REPEATS")) ? (uint32_t)atoi(e)
                                        : ((e = getenv("CCB_REPEATS")) ? (uint32_t)atoi(e) : 9u);
   if (repeats < 3)
      repeats = 3;
   const int fresh_cache = getenv("PC_FRESH_CACHE") != NULL;

   CHECK(vkCreateInstance(
      &(VkInstanceCreateInfo){
         .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
         .pApplicationInfo =
            &(VkApplicationInfo){
               .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
               .pApplicationName = "a740-pipe-create-probe",
               .apiVersion = VK_API_VERSION_1_1 } },
      NULL, &instance));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &nd, NULL));
   VkPhysicalDevice pdevs[16];
   if (nd > 16)
      nd = 16;
   CHECK(vkEnumeratePhysicalDevices(instance, &nd, pdevs));

   VkPhysicalDevice pdev = VK_NULL_HANDLE;
   uint32_t qfi = 0;
   for (uint32_t i = 0; i < nd && pdev == VK_NULL_HANDLE; i++) {
      uint32_t nq = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(pdevs[i], &nq, NULL);
      if (nq > 8)
         nq = 8;
      VkQueueFamilyProperties qfp[8];
      vkGetPhysicalDeviceQueueFamilyProperties(pdevs[i], &nq, qfp);
      for (uint32_t j = 0; j < nq; j++) {
         if (qfp[j].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            pdev = pdevs[i];
            qfi = j;
            break;
         }
      }
   }
   if (pdev == VK_NULL_HANDLE) {
      fprintf(stderr, "no graphics queue\n");
      return 1;
   }

   const float prio = 1.0f;
   VkQueue queue;
   CHECK(vkCreateDevice(pdev,
                        &(VkDeviceCreateInfo){
                           .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                           .queueCreateInfoCount = 1,
                           .pQueueCreateInfos =
                              &(VkDeviceQueueCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                 .queueFamilyIndex = qfi,
                                 .queueCount = 1,
                                 .pQueuePriorities = &prio } },
                        NULL, &device));
   vkGetDeviceQueue(device, qfi, 0, &queue);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pdev, &props);

   /* A colour attachment the pipelines can be created against.  Nothing is rendered, so
    * no framebuffer and no image are needed: a pipeline only refers to the render pass. */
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
                            NULL, &rp));

   /* The fragment shader reads a push constant and one uniform buffer, so the layout has
    * both; the probe never binds a set, it only creates pipelines against this layout. */
   VkDescriptorSetLayout dsl;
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
                                     NULL, &dsl));
   CHECK(vkCreatePipelineLayout(device,
                                &(VkPipelineLayoutCreateInfo){
                                   .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                   .setLayoutCount = 1,
                                   .pSetLayouts = &dsl,
                                   .pushConstantRangeCount = 1,
                                   .pPushConstantRanges =
                                      &(VkPushConstantRange){
                                         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
                                         .offset = 0,
                                         .size = 4 } },
                                NULL, &gfx_pl));

   vs = create_module(a740_cmd_cost_vert_spv,
                      sizeof(a740_cmd_cost_vert_spv) / sizeof(uint32_t));
   fs = create_module(a740_cmd_cost_frag_spv,
                      sizeof(a740_cmd_cost_frag_spv) / sizeof(uint32_t));

   pipes = calloc(n_pipes, sizeof(*pipes));
   double *create = calloc(repeats, sizeof(*create));
   double *destroy = calloc(repeats, sizeof(*destroy));
   if (!pipes || !create || !destroy)
      return 1;

   printf("device=%s pipelines=%u repeats=%u cache=%s\n", props.deviceName, n_pipes,
          repeats, fresh_cache ? "fresh" : "device default");

   const long rss0 = rss_kib();
   for (uint32_t r = 0; r < repeats; r++) {
      VkPipelineCache cache = VK_NULL_HANDLE;
      if (fresh_cache) {
         CHECK(vkCreatePipelineCache(device,
                                     &(VkPipelineCacheCreateInfo){
                                        .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO },
                                     NULL, &cache));
      }

      const uint64_t t0 = now_ns();
      for (uint32_t i = 0; i < n_pipes; i++)
         pipes[i] = make_pipeline(i, cache);
      const uint64_t t1 = now_ns();

      for (uint32_t i = 0; i < n_pipes; i++)
         vkDestroyPipeline(device, pipes[i], NULL);
      const uint64_t t2 = now_ns();

      if (fresh_cache)
         vkDestroyPipelineCache(device, cache, NULL);

      create[r] = (double)(t1 - t0) / (double)n_pipes;
      destroy[r] = (double)(t2 - t1) / (double)n_pipes;
   }
   const long rss1 = rss_kib();

   report("pipeline_create", create, rss1 - rss0);
   report("pipeline_destroy", destroy, 0);

   vkDestroyShaderModule(device, vs, NULL);
   vkDestroyShaderModule(device, fs, NULL);
   vkDestroyPipelineLayout(device, gfx_pl, NULL);
   vkDestroyDescriptorSetLayout(device, dsl, NULL);
   vkDestroyRenderPass(device, rp, NULL);
   vkDestroyDevice(device, NULL);
   vkDestroyInstance(instance, NULL);

   printf("RESULT: OK\n");
   free(pipes);
   free(create);
   free(destroy);
   return 0;
}
