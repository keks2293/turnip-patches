/*
 * Native NV12 benchmark for the 0009 question (patches/0009-*.patch header):
 * what does upstream's `force_linear_tile = true` on
 * VK_FORMAT_G8_B8R8_2PLANE_420_UNORM + VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
 * actually cost on A740, and what would keeping the image tiled buy?
 *
 * One process, one driver, three interleaved phases, so plain-vs-mutable is
 * read inside a single clock state and a build-vs-build A/B is read across
 * runs of this same binary:
 *
 *   plain     NV12 without MUTABLE: always TILE6_3 (UBWC on), untouched by
 *             0009 - the reference for what a tiled NV12 costs.
 *   mutable   NV12 with MUTABLE: upstream linear, 0009 tiled-no-UBWC - the
 *             lever itself.  Same texel counts as `plain`, so a delta is a
 *             layout cost, not a traffic difference.
 *   mixed     vkCmdCopyImage plain <-> mutable: the layout-mismatch copy the
 *             driver may have to stage.
 *
 * Every phase is: upload the whole image from a host buffer (b2i), read it
 * back byte-exact (i2b), then sample plane 0 with a 1920x1080 fullscreen pass
 * and plane 1 with a 960x540 pass, so each pass touches the plane exactly
 * once.  Plane views are the canonical sample views R8_UNORM / R16_UNORM over
 * PLANE_0/PLANE_1, which is
 * the byte-exact reinterpretation 0009's argument rests on: the same pass must
 * return the same pattern bytes from both layouts, and the one-time
 * correctness section checks that before any timing.
 *
 * NV12 images stay in VK_IMAGE_LAYOUT_GENERAL for every operation, so the
 * timed command buffers contain no layout transitions and are identical every
 * iteration.
 *
 * Output: one summary line per phase (gpu_ns/cpu_ns median p5 p95, phases in
 * execution order) plus per-iteration records, the vkGetImageMemoryRequirements
 * size of every image (linear vs tiled allocation shows up here), and the
 * clock state line from the wrapper.  Analyze like the other benches.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#include "a740-nv12-vert-spv.h"
#include "a740-nv12-y-frag-spv.h"
#include "a740-nv12-uv-frag-spv.h"

#define W 1920u
#define H 1080u
#define Y_BYTES ((uint64_t) W * H)
#define UV_BYTES ((uint64_t) W * H / 2)
#define NV12_BYTES (Y_BYTES + UV_BYTES)
#define SMALL 16u /* one-time sampling-correctness framebuffer edge */
#define WARMUP 10u
#define ROUNDS 30u /* per phase; recorded after WARMUP */

#define CHECK(x)                                                               \
   do {                                                                        \
      VkResult r_ = (x);                                                       \
      if (r_ != VK_SUCCESS) {                                                  \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,     \
                 (int) r_);                                                    \
         exit(1);                                                              \
      }                                                                        \
   } while (0)

static uint64_t
now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static int
cmp_u64(const void *a, const void *b)
{
   uint64_t x = *(const uint64_t *) a, y = *(const uint64_t *) b;
   return (x > y) - (x < y);
}

static uint64_t
percentile(uint64_t *sorted, uint32_t n, uint32_t pct)
{
   if (!n)
      return 0;
   return sorted[(uint64_t) (n - 1) * pct / 100u];
}

static uint32_t
find_mem_type(VkPhysicalDeviceMemoryProperties *mp, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
      if ((mp->memoryTypes[i].propertyFlags & want) == want)
         return i;
   return UINT32_MAX;
}

static void
fill_pattern(uint8_t *p, size_t n)
{
   for (size_t i = 0; i < n; i++)
      p[i] = (uint8_t) ((i * 0x1000193u) ^ 0x5a17a17u);
}

struct Image {
   VkImage image;
   VkDeviceMemory memory;
   VkDeviceSize req_size; /* vkGetImageMemoryRequirements: layout witness */
};

static struct Image
create_nv12(VkDevice dev, VkImageCreateFlags flags, VkImageUsageFlags usage,
            uint32_t device_mem)
{
   struct Image im = { 0 };
   CHECK(vkCreateImage(dev, &(VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .flags = flags,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   }, NULL, &im.image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, im.image, &req);
   im.req_size = req.size;
   CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = device_mem,
   }, NULL, &im.memory));
   CHECK(vkBindImageMemory(dev, im.image, im.memory, 0));
   return im;
}

static struct Image
create_rgba8(VkDevice dev, uint32_t w, uint32_t h, uint32_t device_mem)
{
   struct Image im = { 0 };
   CHECK(vkCreateImage(dev, &(VkImageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { w, h, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   }, NULL, &im.image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(dev, im.image, &req);
   im.req_size = req.size;
   CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = device_mem,
   }, NULL, &im.memory));
   CHECK(vkBindImageMemory(dev, im.image, im.memory, 0));
   return im;
}

static void
create_buffer(VkDevice dev, VkDeviceSize size, VkBufferUsageFlags usage,
              uint32_t memory_type, bool map_it, VkBuffer *buffer,
              VkDeviceMemory *memory, void **map)
{
   CHECK(vkCreateBuffer(dev, &(VkBufferCreateInfo){
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   }, NULL, buffer));

   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, *buffer, &req);
   CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = memory_type,
   }, NULL, memory));
   CHECK(vkBindBufferMemory(dev, *buffer, *memory, 0));
   *map = NULL;
   if (map_it)
      CHECK(vkMapMemory(dev, *memory, 0, size, 0, map));
}

static VkImageView
create_plane_view(VkDevice dev, VkImage image, VkImageAspectFlagBits aspect,
                  VkFormat format)
{
   VkImageView view;
   CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo){
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = format,
      .subresourceRange = {
         .aspectMask = aspect,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
   }, NULL, &view));
   return view;
}

static VkShaderModule
create_module(VkDevice dev, const uint32_t *spv, size_t bytes)
{
   VkShaderModule mod;
   CHECK(vkCreateShaderModule(dev, &(VkShaderModuleCreateInfo){
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = bytes,
      .pCode = spv,
   }, NULL, &mod));
   return mod;
}

/* The one render the bench does: single RGBA8 attachment, discard load,
 * store.  Dynamic rendering: on this tree a graphics pipeline carries its
 * framebuffer state through VkPipelineRenderingCreateInfo in the create-info
 * pNext, and a PSO built with a legacy VkRenderPass handle instead crashes
 * in tu_pipeline_builder_init_graphics (measured, Mesa adb5358d556).  The
 * render-pass object itself does exist - tu_CreateRenderPass2 - the dead
 * path is the pipeline binding; a740-msaa-store-bench records into a legacy
 * render pass without a pipeline and works. */
static void
begin_rendering(VkCommandBuffer cb, VkImageView view, uint32_t w, uint32_t h)
{
   VkRenderingAttachmentInfo att = {
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = view,
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
   };
   vkCmdBeginRendering(cb, &(VkRenderingInfo){
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = { { 0, 0 }, { w, h } },
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &att,
   });
}

int
main(void)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-nv12-bench",
      .applicationVersion = 1,
      .pEngineName = "none",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance instance;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   }, NULL, &instance));

   uint32_t pd_count = 1;
   VkPhysicalDevice pd;
   CHECK(vkEnumeratePhysicalDevices(instance, &pd_count, &pd));
   if (!pd_count) {
      fprintf(stderr, "FATAL no Vulkan device\n");
      return 1;
   }

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);

   uint32_t qf_count = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
   VkQueueFamilyProperties *qfs = calloc(qf_count, sizeof(*qfs));
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < qf_count; i++) {
      if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }
   free(qfs);
   if (qf == UINT32_MAX) {
      fprintf(stderr, "FATAL no graphics queue\n");
      return 1;
   }

   float priority = 1.0f;
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &(VkDeviceQueueCreateInfo){
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = qf,
         .queueCount = 1,
         .pQueuePriorities = &priority,
      },
   }, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   uint32_t device_mem =
      find_mem_type(&mp, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   uint32_t host_mem = find_mem_type(&mp, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (device_mem == UINT32_MAX || host_mem == UINT32_MAX) {
      fprintf(stderr, "FATAL no suitable memory types\n");
      return 1;
   }

   /* The three subjects.  `plain` exists twice on purpose: mixed copies need
    * an image that is definitely not the one being timed in the same op. */
   const VkImageUsageFlags nv12_usage =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_SAMPLED_BIT;
   struct Image plain = create_nv12(dev, 0, nv12_usage, device_mem);
   struct Image plain2 = create_nv12(dev, 0, nv12_usage, device_mem);
   struct Image mut =
      create_nv12(dev, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, nv12_usage,
                  device_mem);

   /* Two NV12 images of the same create flags must be byte-for-byte
    * interchangeable as copy partners; two of different flags tell the
    * allocation story through req_size. */
   if (plain.req_size != plain2.req_size) {
      fprintf(stderr, "FATAL plain NV12 size varies: %" PRIu64 " vs %" PRIu64
                      "\n",
              plain.req_size, plain2.req_size);
      return 1;
   }

   struct Image color_big = create_rgba8(dev, W, H, device_mem);
   struct Image color_small = create_rgba8(dev, SMALL, SMALL, device_mem);

   VkBuffer srcbuf, readbuf, colorbuf;
   VkDeviceMemory srcmem, readmem, colormem;
   void *srcmap, *readmap, *colormap;
   create_buffer(dev, NV12_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host_mem,
                 true, &srcbuf, &srcmem, &srcmap);
   create_buffer(dev, NV12_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT, host_mem,
                 true, &readbuf, &readmem, &readmap);
   create_buffer(dev, SMALL * SMALL * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                 host_mem, true, &colorbuf, &colormem, &colormap);
   fill_pattern(srcmap, NV12_BYTES);

   bool timestamps = props.limits.timestampPeriod > 0.0f;
   VkQueryPool query = VK_NULL_HANDLE;
   if (timestamps)
      CHECK(vkCreateQueryPool(dev, &(VkQueryPoolCreateInfo){
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TIMESTAMP,
         .queryCount = 2,
      }, NULL, &query));

   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   }, NULL, &pool));
   VkCommandBuffer init_cb, check_cb;
   VkCommandBuffer timed[3];
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &init_cb));
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   }, &check_cb));
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 3,
   }, timed));

   /* Sampler objects: plane views + one point sampler + the two pipelines. */
   VkSampler sampler;
   CHECK(vkCreateSampler(dev, &(VkSamplerCreateInfo){
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   }, NULL, &sampler));

   VkDescriptorSetLayout set_layout;
   CHECK(vkCreateDescriptorSetLayout(dev, &(VkDescriptorSetLayoutCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 1,
      .pBindings = &(VkDescriptorSetLayoutBinding){
         .binding = 0,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      },
   }, NULL, &set_layout));
   VkPipelineLayout pipe_layout;
   CHECK(vkCreatePipelineLayout(dev, &(VkPipelineLayoutCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &set_layout,
   }, NULL, &pipe_layout));

   /* Turnip on this tree is dynamic-rendering only (no vkCreateRenderPass
    * entry point), so the pipelines carry a VkPipelineRenderingCreateInfo
    * naming the single RGBA8 attachment instead. */
   VkPipelineRenderingCreateInfo pri = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats =
         &(VkFormat){ VK_FORMAT_R8G8B8A8_UNORM },
   };

   VkShaderModule vs =
      create_module(dev, a740_nv12_vert_spv, sizeof(a740_nv12_vert_spv));
   VkShaderModule frag_y =
      create_module(dev, a740_nv12_y_frag_spv, sizeof(a740_nv12_y_frag_spv));
   VkShaderModule frag_uv =
      create_module(dev, a740_nv12_uv_frag_spv, sizeof(a740_nv12_uv_frag_spv));

   VkPipelineCache pcache;
   CHECK(vkCreatePipelineCache(dev, &(VkPipelineCacheCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
   }, NULL, &pcache));

   VkPipeline graphics_pipe; /* linked with each fragment stage in turn */
   VkPipeline pipes[2];
   for (unsigned i = 0; i < 2; i++) {
      VkShaderModule fs = i ? frag_uv : frag_y;
      VkGraphicsPipelineCreateInfo pci = {
         .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
         .stageCount = 2,
         .pStages = (VkPipelineShaderStageCreateInfo[]){
            {
               .sType =
                  VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
               .stage = VK_SHADER_STAGE_VERTEX_BIT,
               .module = vs,
               .pName = "main",
            },
            {
               .sType =
                  VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
               .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
               .module = fs,
               .pName = "main",
            },
         },
         .pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
         },
         .pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
         },
         .pViewportState = &(VkPipelineViewportStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
         },
         .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
            .lineWidth = 1.0f,
         },
         .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
         },
         .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){
            .sType =
               VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &(VkPipelineColorBlendAttachmentState){
               .colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                                 VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT |
                                 VK_COLOR_COMPONENT_A_BIT,
            },
         },
         .pDynamicState = &(VkPipelineDynamicStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates =
               (VkDynamicState[]){ VK_DYNAMIC_STATE_VIEWPORT,
                                   VK_DYNAMIC_STATE_SCISSOR },
         },
         .layout = pipe_layout,
         .renderPass = VK_NULL_HANDLE,
         .subpass = 0,
         .pNext = &pri,
      };
      CHECK(vkCreateGraphicsPipelines(dev, pcache, 1, &pci, NULL, &graphics_pipe));
      pipes[i] = graphics_pipe;
   }

   VkImageView y_views[2], uv_views[2];
   y_views[0] = create_plane_view(dev, plain.image, VK_IMAGE_ASPECT_PLANE_0_BIT,
                                  VK_FORMAT_R8_UNORM);
   uv_views[0] =
      create_plane_view(dev, plain.image, VK_IMAGE_ASPECT_PLANE_1_BIT,
                        VK_FORMAT_R8G8_UNORM);
   y_views[1] = create_plane_view(dev, mut.image, VK_IMAGE_ASPECT_PLANE_0_BIT,
                                  VK_FORMAT_R8_UNORM);
   uv_views[1] =
      create_plane_view(dev, mut.image, VK_IMAGE_ASPECT_PLANE_1_BIT,
                        VK_FORMAT_R8G8_UNORM);

   VkDescriptorPool desc_pool;
   CHECK(vkCreateDescriptorPool(dev, &(VkDescriptorPoolCreateInfo){
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 8,
      .poolSizeCount = 1,
      .pPoolSizes = &(VkDescriptorPoolSize){
         .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = 8,
      },
   }, NULL, &desc_pool));
   VkDescriptorSet sets[2];
   for (unsigned i = 0; i < 2; i++) {
      CHECK(vkAllocateDescriptorSets(dev, &(VkDescriptorSetAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = desc_pool,
         .descriptorSetCount = 1,
         .pSetLayouts = &set_layout,
      }, &sets[i]));
      VkDescriptorImageInfo di = {
         .sampler = sampler,
         .imageView = y_views[i],
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
      };
      /* The two passes bind the same descriptor slot with different views, so
       * each view gets its own set (uv_sets below). */
      vkUpdateDescriptorSets(dev, 1,
                             &(VkWriteDescriptorSet){
                                .sType =
                                   VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = sets[i],
                                .dstBinding = 0,
                                .descriptorCount = 1,
                                .descriptorType =
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                .pImageInfo = &di,
                             },
                             0, NULL);
   }
   VkDescriptorSet uv_sets[2];
   for (unsigned i = 0; i < 2; i++) {
      CHECK(vkAllocateDescriptorSets(dev, &(VkDescriptorSetAllocateInfo){
         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
         .descriptorPool = desc_pool,
         .descriptorSetCount = 1,
         .pSetLayouts = &set_layout,
      }, &uv_sets[i]));
      VkDescriptorImageInfo di = {
         .sampler = sampler,
         .imageView = uv_views[i],
         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
      };
      vkUpdateDescriptorSets(dev, 1,
                             &(VkWriteDescriptorSet){
                                .sType =
                                   VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                .dstSet = uv_sets[i],
                                .dstBinding = 0,
                                .descriptorCount = 1,
                                .descriptorType =
                                   VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                .pImageInfo = &di,
                             },
                             0, NULL);
   }

   static const VkImageSubresourceRange full_nv12 = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .levelCount = 1,
      .layerCount = 1,
   };
   static const VkImageSubresourceRange full_color = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .levelCount = 1,
      .layerCount = 1,
   };

   VkImageView color_big_view, color_small_view;
   for (unsigned i = 0; i < 2; i++) {
      VkImage image = i ? color_small.image : color_big.image;
      VkImageView *out = i ? &color_small_view : &color_big_view;
      CHECK(vkCreateImageView(dev, &(VkImageViewCreateInfo){
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = image,
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = VK_FORMAT_R8G8B8A8_UNORM,
         .subresourceRange = full_color,
      }, NULL, out));
   }


   /* Init: leave every NV12 image in GENERAL with defined content. */
   CHECK(vkBeginCommandBuffer(init_cb, &(VkCommandBufferBeginInfo){
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));
   struct Image *nv12s[3] = { &plain, &plain2, &mut };
   for (unsigned i = 0; i < 3; i++) {
      vkCmdPipelineBarrier(init_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &(VkImageMemoryBarrier){
                              .sType =
                                 VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .image = nv12s[i]->image,
                              .subresourceRange = full_nv12,
                           });
   }
   struct Image *colors[2] = { &color_big, &color_small };
   for (unsigned i = 0; i < 2; i++) {
      vkCmdPipelineBarrier(init_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                           NULL, 0, NULL, 1, &(VkImageMemoryBarrier){
                              .sType =
                                 VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .image = colors[i]->image,
                              .subresourceRange = full_color,
                           });
   }
   CHECK(vkEndCommandBuffer(init_cb));
   CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &init_cb,
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   /* Buffer<->image records reused everywhere.  Multi-planar images take one
    * region per plane (COLOR aspect is only valid for image->image copies):
    * plane 0 is W x H R8 at offset 0, plane 1 is W/2 x H/2 R16G16 at
    * Y_BYTES, and both pack to exactly NV12_BYTES in the host buffer. */
   VkBufferImageCopy nv12_copy[2] = {
      {
         .bufferOffset = 0,
         .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT,
                               .layerCount = 1 },
         .imageExtent = { W, H, 1 },
      },
      {
         .bufferOffset = Y_BYTES,
         .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_PLANE_1_BIT,
                               .layerCount = 1 },
         .imageExtent = { W / 2, H / 2, 1 },
      },
   };
   VkImageCopy img_copy = {
      .srcSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                          .layerCount = 1 },
      .dstSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                          .layerCount = 1 },
      .extent = { W, H, 1 },
   };

   const struct {
      const char *name;
      VkImage src, dst; /* nv12 subjects for the phase; mixed uses both */
   } phases[] = {
      { "plain", plain.image, plain.image },
      { "mixed", plain2.image, mut.image },
      { "mutable", mut.image, mut.image },
   };

   /* One-time sampling correctness: render the SMALL target from each subject
    * and compare the texel bytes with the pattern.  This is the 0009 claim
    * under test: an R8_UNORM / R8G8_UNORM view must read the same bytes from
    * the linear and the tiled layout. */
   for (unsigned i = 0; i < 2; i++) {
      VkImage subject = i ? mut.image : plain.image;
      CHECK(vkBeginCommandBuffer(check_cb, &(VkCommandBufferBeginInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
      vkCmdCopyBufferToImage(check_cb, srcbuf, subject,
                             VK_IMAGE_LAYOUT_GENERAL, 2, nv12_copy);
      /* Diagnostic split for the plane-1 failure: read the subject straight
       * back before any sampling, so a byte mismatch is attributable to the
       * copy path and not the view. */
      vkCmdPipelineBarrier(check_cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .image = subject,
                              .subresourceRange = full_nv12,
                           });
      vkCmdCopyImageToBuffer(check_cb, subject, VK_IMAGE_LAYOUT_GENERAL,
                             readbuf, 2, nv12_copy);
      for (unsigned p = 0; p < 2; p++) {
      begin_rendering(check_cb, color_small_view, SMALL, SMALL);
         vkCmdBindPipeline(check_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[p]);
         vkCmdBindDescriptorSets(check_cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 pipe_layout, 0, 1,
                                 p ? &uv_sets[i] : &sets[i], 0, NULL);
         VkViewport vp = { 0, 0, (float) SMALL, (float) SMALL, 0.0f, 1.0f };
         vkCmdSetViewport(check_cb, 0, 1, &vp);
         VkRect2D sc = { { 0, 0 }, { SMALL, SMALL } };
         vkCmdSetScissor(check_cb, 0, 1, &sc);
         vkCmdDraw(check_cb, 3, 1, 0, 0);
         vkCmdEndRendering(check_cb);
      }
      vkCmdPipelineBarrier(check_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              .image = color_small.image,
                              .subresourceRange = full_color,
                           });
      vkCmdCopyImageToBuffer(check_cb, color_small.image,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, colorbuf, 1,
                             &(VkBufferImageCopy){
                                .imageSubresource = {
                                   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                   .layerCount = 1 },
                                .imageExtent = { SMALL, SMALL, 1 },
                             });
      /* Back to the steady layout the render pass expects. */
      vkCmdPipelineBarrier(check_cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0,
                           NULL, 1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .image = color_small.image,
                              .subresourceRange = full_color,
                           });
      CHECK(vkEndCommandBuffer(check_cb));
      CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &check_cb,
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));

      for (size_t d = 0; d < NV12_BYTES; d++) {
         if (((uint8_t *) readmap)[d] != ((uint8_t *) srcmap)[d]) {
            fprintf(stderr,
                    "FATAL copy check %s: readback differs at %zu (%s plane), "
                    "got %u want %u\n",
                    i ? "mutable" : "plain", d,
                    d < Y_BYTES ? "plane0" : "plane1",
                    ((uint8_t *) readmap)[d], ((uint8_t *) srcmap)[d]);
            return 1;
         }
      }

      /* The UV pass overwrote the small target last; check it, then rerun the
       * Y pass alone and check that too.  The UV shader writes the plane-1
       * sample bytes straight from the R8G8 view: R = byte u, G = byte u+1. */
      uint8_t *got = colormap;
      const uint8_t *pat = srcmap;
      for (unsigned y = 0; y < SMALL; y++) {
         for (unsigned x = 0; x < SMALL; x++) {
            uint64_t off = ((uint64_t) y * SMALL + x) * 4;
            /* The UV pass renders SMALL x SMALL against chroma coordinates,
             * so pixel (x, y) reads chroma texel (x, y). */
            uint64_t u = (uint64_t) Y_BYTES + (uint64_t) y * W +
                         (uint64_t) x * 2;
            if (got[off] != pat[u] || got[off + 1] != pat[u + 1]) {
               fprintf(stderr,
                       "FATAL sampling check %s plane1 at %u,%u: got %u,%u "
                       "want %u,%u\n",
                       i ? "mutable" : "plain", x, y, got[off], got[off + 1],
                       pat[u], pat[u + 1]);
               return 1;
            }
         }
      }
      /* Re-run only the Y pass, then check the plane-0 bytes. */
      CHECK(vkBeginCommandBuffer(check_cb, &(VkCommandBufferBeginInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
      begin_rendering(check_cb, color_small_view, SMALL, SMALL);
      vkCmdBindPipeline(check_cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[0]);
      vkCmdBindDescriptorSets(check_cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              pipe_layout, 0, 1, &sets[i], 0, NULL);
      VkViewport vp = { 0, 0, (float) SMALL, (float) SMALL, 0.0f, 1.0f };
      vkCmdSetViewport(check_cb, 0, 1, &vp);
      VkRect2D sc = { { 0, 0 }, { SMALL, SMALL } };
      vkCmdSetScissor(check_cb, 0, 1, &sc);
      vkCmdDraw(check_cb, 3, 1, 0, 0);
      vkCmdEndRendering(check_cb);
      vkCmdPipelineBarrier(check_cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                           1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              .image = color_small.image,
                              .subresourceRange = full_color,
                           });
      vkCmdCopyImageToBuffer(check_cb, color_small.image,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, colorbuf, 1,
                             &(VkBufferImageCopy){
                                .imageSubresource = {
                                   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                   .layerCount = 1 },
                                .imageExtent = { SMALL, SMALL, 1 },
                             });
      /* Back to the steady layout the render pass expects. */
      vkCmdPipelineBarrier(check_cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0,
                           NULL, 1, &(VkImageMemoryBarrier){
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .image = color_small.image,
                              .subresourceRange = full_color,
                           });
      CHECK(vkEndCommandBuffer(check_cb));
      CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &check_cb,
      }, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
      for (unsigned y = 0; y < SMALL; y++) {
         for (unsigned x = 0; x < SMALL; x++) {
            uint64_t off = ((uint64_t) y * SMALL + x) * 4;
            uint64_t u = (uint64_t) y * W + x;
            if (got[off] != pat[u]) {
               fprintf(stderr,
                       "FATAL sampling check %s plane0 at %u,%u: got %u want "
                       "%u\n",
                       i ? "mutable" : "plain", x, y, got[off], pat[u]);
               return 1;
            }
         }
      }
   }

   /* Timed command buffers.  plain/mutable: upload, readback, sample both
    * planes.  mixed: two whole-image copies in both directions. */
   for (unsigned p = 0; p < 3; p++) {
      CHECK(vkBeginCommandBuffer(timed[p], &(VkCommandBufferBeginInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      }));
      if (timestamps)
         vkCmdWriteTimestamp(timed[p], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             query, 0);
      if (p == 1) {
         vkCmdCopyImage(timed[p], phases[0].src, VK_IMAGE_LAYOUT_GENERAL,
                        phases[1].dst, VK_IMAGE_LAYOUT_GENERAL, 1, &img_copy);
         vkCmdCopyImage(timed[p], mut.image, VK_IMAGE_LAYOUT_GENERAL,
                        plain2.image, VK_IMAGE_LAYOUT_GENERAL, 1, &img_copy);
      } else {
         VkImage img = phases[p].src;
         vkCmdCopyBufferToImage(timed[p], srcbuf, img, VK_IMAGE_LAYOUT_GENERAL,
                                2, nv12_copy);
         vkCmdCopyImageToBuffer(timed[p], img, VK_IMAGE_LAYOUT_GENERAL,
                                readbuf, 2, nv12_copy);
         for (unsigned pl = 0; pl < 2; pl++) {
            begin_rendering(timed[p], color_big_view, W, H);
            vkCmdBindPipeline(timed[p], VK_PIPELINE_BIND_POINT_GRAPHICS,
                              pipes[pl]);
            unsigned idx = p ? 1 : 0; /* p==2 is mutable, p==0 plain */
            vkCmdBindDescriptorSets(timed[p], VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    pipe_layout, 0, 1,
                                    pl ? &uv_sets[idx] : &sets[idx], 0, NULL);
            /* The Y pass covers the luma plane (W x H), the UV pass the
             * half-resolution chroma plane (W/2 x H/2); each reads its plane
             * exactly once. */
            VkViewport vp = { 0.0f, 0.0f, (float) (pl ? W / 2 : W),
                              (float) (pl ? H / 2 : H), 0.0f, 1.0f };
            vkCmdSetViewport(timed[p], 0, 1, &vp);
            VkRect2D sc = { { 0, 0 }, { pl ? W / 2 : W, pl ? H / 2 : H } };
            vkCmdSetScissor(timed[p], 0, 1, &sc);
            vkCmdDraw(timed[p], 3, 1, 0, 0);
            vkCmdEndRendering(timed[p]);
         }
      }
      if (timestamps)
         vkCmdWriteTimestamp(timed[p], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             query, 1);
      CHECK(vkEndCommandBuffer(timed[p]));
   }

   struct Rec {
      uint64_t gpu, cpu;
   } rec[3][ROUNDS];
   uint32_t nrec[3] = { 0, 0, 0 };

   for (uint32_t r = 0; r < WARMUP + ROUNDS; r++) {
      for (unsigned p = 0; p < 3; p++) {
         if (timestamps)
            vkResetQueryPool(dev, query, 0, 2);
         uint64_t t0 = now_ns();
         CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &timed[p],
         }, VK_NULL_HANDLE));
         CHECK(vkQueueWaitIdle(queue));
         uint64_t t1 = now_ns();
         if (r >= WARMUP && nrec[p] < ROUNDS) {
            rec[p][nrec[p]].cpu = t1 - t0;
            rec[p][nrec[p]].gpu = 0;
            if (timestamps) {
               uint64_t ts[2];
               CHECK(vkGetQueryPoolResults(dev, query, 0, 2, sizeof(ts), ts,
                                           sizeof(uint64_t),
                                           VK_QUERY_RESULT_64_BIT |
                                              VK_QUERY_RESULT_WAIT_BIT));
               if (ts[1] >= ts[0])
                  rec[p][nrec[p]].gpu =
                     (uint64_t) ((double) (ts[1] - ts[0]) *
                                  props.limits.timestampPeriod);
            }
            nrec[p]++;
         }
      }
   }

   /* Byte-exact roundtrip after the timing (the last timed loop wrote the
    * readback through the same commands that were measured). */
   CHECK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &timed[2],
   }, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
   bool roundtrip_ok = memcmp(readmap, srcmap, NV12_BYTES) == 0;

   printf("device=%s workload=nv12 w=%u h=%u warmup=%u rounds=%u timestamps=%d\n",
          props.deviceName, W, H, WARMUP, ROUNDS, timestamps ? 1 : 0);
   printf("verify=plane-view-bytes,roundtrip=%d mem_bytes plain=%" PRIu64
          " mutable=%" PRIu64 " plain_again=%" PRIu64 "\n",
          roundtrip_ok ? 1 : 0, plain.req_size, mut.req_size, plain2.req_size);

   for (unsigned p = 0; p < 3; p++) {
      static uint64_t gtmp[ROUNDS], ctmp[ROUNDS];
      for (uint32_t i = 0; i < nrec[p]; i++) {
         gtmp[i] = rec[p][i].gpu;
         ctmp[i] = rec[p][i].cpu;
      }
      qsort(gtmp, nrec[p], sizeof(uint64_t), cmp_u64);
      qsort(ctmp, nrec[p], sizeof(uint64_t), cmp_u64);
      printf("phase=%s gpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64
             " cpu_ns median=%" PRIu64 " p5=%" PRIu64 " p95=%" PRIu64 "\n",
             phases[p].name, percentile(gtmp, nrec[p], 50),
             percentile(gtmp, nrec[p], 5), percentile(gtmp, nrec[p], 95),
             percentile(ctmp, nrec[p], 50), percentile(ctmp, nrec[p], 5),
             percentile(ctmp, nrec[p], 95));
   }
   for (uint32_t i = 0; i < ROUNDS; i++) {
      for (unsigned p = 0; p < 3; p++) {
         if (i < nrec[p])
            printf("iter=%u phase=%s gpu_ns=%" PRIu64 " cpu_ns=%" PRIu64 "\n", i,
                   phases[p].name, rec[p][i].gpu, rec[p][i].cpu);
      }
   }
   return roundtrip_ok ? 0 : 1;
}
