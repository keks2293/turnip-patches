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
 *   mem: lines are the kernel's own account of what this client still owns
 *         (drm-total-memory / drm-resident-memory from the render node's fdinfo).  RSS
 *         is not a witness for a driver that caches GEM objects: the pages belong to
 *         the GEM object, and the process only maps it while writing (the same reason
 *         results/mem-candidates-audit.log reads fdinfo).
 *
 *   PC_PIPELINES=<n>    pipelines per cycle (default 16)
 *   PC_REPEATS=<n>      cycles (default 9)
 *   PC_FRESH_CACHE=1    a new VkPipelineCache per cycle, so nothing is a cache hit
 */

#include <ctype.h>
#include <dirent.h>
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

/* The kernel's account of the GEM objects this client owns.  The render node's fd is
 * opened by the loader for the driver, so no driver-side hook is needed; it is found by
 * scanning /proc/self/fd, which is also what tests/a740-mem-retention-probe.c does.
 * The kernel writes that file while walking its object list, so a read racing a GEM
 * close can come back without the memory lines: retry rather than report a hole.
 */
static int
drm_fdnum(long *total_out)
{
   DIR *d = opendir("/proc/self/fd");
   if (!d)
      return -1;

   int best = -1;
   long best_total = -1;
   struct dirent *de;
   while ((de = readdir(d)) != NULL) {
      if (!isdigit((unsigned char) de->d_name[0]))
         continue;
      char link[300], target[256];
      snprintf(link, sizeof(link), "/proc/self/fd/%.280s", de->d_name);
      ssize_t n = readlink(link, target, sizeof(target) - 1);
      if (n <= 0)
         continue;
      target[n] = '\0';
      if (strncmp(target, "/dev/dri/", 9) != 0)
         continue;

      char path[300];
      snprintf(path, sizeof(path), "/proc/self/fdinfo/%.280s", de->d_name);
      FILE *f = fopen(path, "r");
      if (!f)
         continue;
      char line[256];
      long total = -1;
      while (fgets(line, sizeof(line), f)) {
         if (strncmp(line, "drm-total-memory:", 17) == 0)
            total = strtol(line + 17, NULL, 10);
      }
      fclose(f);
      if (total >= 0 && (best < 0 || total > best_total)) {
         best = atoi(de->d_name);
         best_total = total;
      }
   }
   closedir(d);
   if (total_out)
      *total_out = best_total;
   return best;
}

struct drm_mem {
   long total_kib;
   long resident_kib;
};

static struct drm_mem
drm_mem_read(int fdnum)
{
   struct drm_mem m = { -1, -1 };
   char path[128];
   snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", fdnum);

   for (int attempt = 0; attempt < 4; attempt++) {
      FILE *f = fopen(path, "r");
      if (!f)
         break;
      char line[256];
      long total = -1, resident = -1;
      while (fgets(line, sizeof(line), f)) {
         if (strncmp(line, "drm-total-memory:", 17) == 0)
            total = strtol(line + 17, NULL, 10);
         else if (strncmp(line, "drm-resident-memory:", 20) == 0)
            resident = strtol(line + 20, NULL, 10);
      }
      fclose(f);
      m.total_kib = total;
      m.resident_kib = resident;
      if (total >= 0 && resident >= 0)
         break;
      struct timespec ts = { .tv_sec = 0, .tv_nsec = 50 * 1000 * 1000 };
      nanosleep(&ts, NULL);
   }
   return m;
}

static void
mem_report(const char *when, int fdnum)
{
   if (fdnum < 0) {
      printf("mem: when=%-16s drm_total_kib=n/a\n", when);
      return;
   }
   struct drm_mem m = drm_mem_read(fdnum);
   printf("mem: when=%-16s drm_total_kib=%-8ld drm_resident_kib=%ld\n", when,
          m.total_kib, m.resident_kib);
   fflush(stdout);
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
   const int drm_fd = drm_fdnum(NULL);
   mem_report("base", drm_fd);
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

      if (r == 0 || r + 1 == repeats)
         mem_report(r == 0 ? "after_cycle1" : "after_last_cycle", drm_fd);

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
