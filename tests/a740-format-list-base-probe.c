/*
 * A mutable image's own format is a legal view whether or not the app wrote it
 * into VkImageFormatListCreateInfo.  The driver must answer every layout
 * question about the set {base} U list, not about the list alone.
 *
 * Two pairs, each created with the same base format and cleared with the same
 * colour, then sampled through the view format by a compute shader:
 *
 *   A  base R8G8_UNORM, list {R16_UNORM}              <- base omitted
 *   B  base R8G8_UNORM, list {R16_UNORM, R8G8_UNORM}  <- control
 *   D  base R16_UNORM,  list {R8G8_UNORM}             <- base omitted
 *   E  base R16_UNORM,  list {R8G8_UNORM, R16_UNORM}  <- control
 *
 * A and B describe the same set of formats, so they must get the same layout
 * (checked through vkGetImageMemoryRequirements) and the same bytes through
 * the shared view.  The same holds for D and E.
 *
 * Before the fix the driver looked only at the list: a one-format list was
 * declared self-compatible, so A and D stayed tiled and compressed while B and
 * E went linear, and the sampled words of the omitted-base image disagreed
 * with the control.
 *
 * Exit code 0 when both layouts and both readbacks agree, 1 when any disagrees,
 * 2 on setup error.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-format-list-base-spv.h"

#define W 64
#define H 32
#define WORDS (W * H)
#define BYTES (WORDS * 4) /* one 32-bit word per texel, as the shader stores */

#define CHECK(x)                                                        \
   do {                                                                 \
      VkResult r_ = (x);                                                \
      if (r_ != VK_SUCCESS) {                                          \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,  \
                 #x, (int) r_);                                        \
         exit(2);                                                       \
      }                                                                 \
   } while (0)

static VkInstance instance;
static VkPhysicalDevice phys;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout pipe_layout;
static VkPipeline pipeline;
static VkSampler sampler;
static VkDescriptorPool desc_pool;

static const char *image_names[] = {"A base-omitted", "B control",
                                    "D base-omitted", "E control"};
static VkImage images[4];
static VkImageView views[4];
static VkDeviceSize image_sizes[4];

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

static VkImage
make_image(VkFormat base, const VkFormat *list_formats, uint32_t n_views,
           VkDeviceSize *size)
{
   VkImageFormatListCreateInfo list = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .viewFormatCount = n_views,
      .pViewFormats = list_formats,
   };
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &list,
      .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = base,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(device, &ici, NULL, &image));

   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, image, &req);
   *size = req.size;

   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory(req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };
   VkDeviceMemory mem;
   CHECK(vkAllocateMemory(device, &ai, NULL, &mem));
   CHECK(vkBindImageMemory(device, image, mem, 0));
   return image;
}

/* The layout the driver would choose, without allocating: the test uses it for
 * the informational self-list rows, where no control image exists.
 */
static VkDeviceSize
query_size(VkFormat base, const VkFormat *list_formats, uint32_t n_views)
{
   VkImageFormatListCreateInfo list = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .viewFormatCount = n_views,
      .pViewFormats = list_formats,
   };
   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = &list,
      .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = base,
      .extent = {W, H, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(device, &ici, NULL, &image));
   VkMemoryRequirements req;
   vkGetImageMemoryRequirements(device, image, &req);
   vkDestroyImage(device, image, NULL);
   return req.size;
}

static VkBuffer
make_buffer(VkDeviceSize size, VkDeviceMemory *mem_out)
{
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buf;
   CHECK(vkCreateBuffer(device, &bci, NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(device, buf, &req);
   VkMemoryAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = find_memory(req.memoryTypeBits,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };
   CHECK(vkAllocateMemory(device, &ai, NULL, mem_out));
   CHECK(vkBindBufferMemory(device, buf, *mem_out, 0));
   return buf;
}

/* Clear the image through its own format, sample one view, store the words. */
static void
sample_view(uint32_t i, VkBuffer out)
{
   VkCommandBufferAllocateInfo ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(device, &ai, &cb));
   VkCommandBufferBeginInfo bi = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb, &bi));

   VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
   VkImageMemoryBarrier to_dst = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = 0,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = images[i],
      .subresourceRange = range,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &to_dst);

   VkClearColorValue clear = {.float32 = {0.25f, 0.5f, 0.75f, 1.0f}};
   vkCmdClearColorImage(cb, images[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        &clear, 1, &range);

   VkImageMemoryBarrier to_read = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = images[i],
      .subresourceRange = range,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0,
                        NULL, 1, &to_read);

   VkDescriptorImageInfo dii = {
      .sampler = sampler,
      .imageView = views[i],
      .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
   };
   VkDescriptorBufferInfo dbi = {.buffer = out, .offset = 0,
                                 .range = VK_WHOLE_SIZE};
   VkDescriptorSetAllocateInfo dai = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = desc_pool,
      .descriptorSetCount = 1,
      .pSetLayouts = &set_layout,
   };
   VkDescriptorSet set;
   CHECK(vkAllocateDescriptorSets(device, &dai, &set));

   VkWriteDescriptorSet w[2] = {
      {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = set,
         .dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .pImageInfo = &dii,
      },
      {
         .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
         .dstSet = set,
         .dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
         .pBufferInfo = &dbi,
      },
   };
   vkUpdateDescriptorSets(device, 2, w, 0, NULL);

   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0,
                           1, &set, 0, NULL);
   vkCmdDispatch(cb, W / 8, H / 8, 1);
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));
   vkFreeCommandBuffers(device, pool, 1, &cb);
}

int
main(void)
{
   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-format-list-base-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   };
   CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   VkPhysicalDevice *devs = calloc(n, sizeof(*devs));
   CHECK(vkEnumeratePhysicalDevices(instance, &n, devs));
   phys = devs[0];
   free(devs);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(phys, &props);
   printf("device: %s\n", props.deviceName);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, NULL);
   VkQueueFamilyProperties *q = calloc(qn, sizeof(*q));
   vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, q);
   uint32_t qi = UINT32_MAX;
   for (uint32_t i = 0; i < qn; i++)
      if (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qi = i; break; }
   free(q);
   if (qi == UINT32_MAX) { fprintf(stderr, "no compute queue\n"); return 2; }

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qi,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   CHECK(vkCreateDevice(phys, &dci, NULL, &device));
   vkGetDeviceQueue(device, qi, 0, &queue);

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qi,
   };
   CHECK(vkCreateCommandPool(device, &pci, NULL, &pool));

   /* The four images and their view formats. */
   static const VkFormat a_list[] = {VK_FORMAT_R16_UNORM};
   static const VkFormat b_list[] = {VK_FORMAT_R16_UNORM,
                                     VK_FORMAT_R8G8_UNORM};
   static const VkFormat d_list[] = {VK_FORMAT_R8G8_UNORM};
   static const VkFormat e_list[] = {VK_FORMAT_R8G8_UNORM,
                                     VK_FORMAT_R16_UNORM};
   static const VkFormat view_formats[4] = {
      VK_FORMAT_R16_UNORM, VK_FORMAT_R16_UNORM,
      VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_UNORM};
   images[0] = make_image(VK_FORMAT_R8G8_UNORM, a_list, 1, &image_sizes[0]);
   images[1] = make_image(VK_FORMAT_R8G8_UNORM, b_list, 2, &image_sizes[1]);
   images[2] = make_image(VK_FORMAT_R16_UNORM, d_list, 1, &image_sizes[2]);
   images[3] = make_image(VK_FORMAT_R16_UNORM, e_list, 2, &image_sizes[3]);

   for (unsigned i = 0; i < 4; i++) {
      VkImageViewCreateInfo vci = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
         .image = images[i],
         .viewType = VK_IMAGE_VIEW_TYPE_2D,
         .format = view_formats[i],
         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
      };
      CHECK(vkCreateImageView(device, &vci, NULL, &views[i]));
   }

   VkSamplerCreateInfo sci = {
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_NEAREST,
      .minFilter = VK_FILTER_NEAREST,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
   };
   CHECK(vkCreateSampler(device, &sci, NULL, &sampler));

   VkDescriptorSetLayoutBinding bindings[2] = {
      {.binding = 0,
       .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
       .descriptorCount = 1,
       .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
      {.binding = 1,
       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
       .descriptorCount = 1,
       .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
   };
   VkDescriptorSetLayoutCreateInfo slci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = 2,
      .pBindings = bindings,
   };
   CHECK(vkCreateDescriptorSetLayout(device, &slci, NULL, &set_layout));

   VkDescriptorPoolSize ps[2] = {
      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8},
      {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
   };
   VkDescriptorPoolCreateInfo dpci = {
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = 8,
      .poolSizeCount = 2,
      .pPoolSizes = ps,
   };
   CHECK(vkCreateDescriptorPool(device, &dpci, NULL, &desc_pool));

   VkShaderModuleCreateInfo smci = {
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = sizeof(a740_format_list_base_spv),
      .pCode = a740_format_list_base_spv,
   };
   VkShaderModule module;
   CHECK(vkCreateShaderModule(device, &smci, NULL, &module));

   VkPipelineLayoutCreateInfo plci = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &set_layout,
   };
   CHECK(vkCreatePipelineLayout(device, &plci, NULL, &pipe_layout));

   VkComputePipelineCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = module,
                .pName = "main"},
      .layout = pipe_layout,
   };
   CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, NULL,
                                  &pipeline));

   int bad = 0;

   /* Informational: a list that names only the base keeps the layout the base
    * would get on its own.  These sizes are device-specific, so they are
    * printed rather than asserted; what the fix must not do is disable UBWC
    * merely because the app wrote the base out.
    */
   static const VkFormat self16[] = {VK_FORMAT_R16_UNORM};
   static const VkFormat self_r8g8[] = {VK_FORMAT_R8G8_UNORM};
   static const VkFormat self_r8g8_twice[] = {VK_FORMAT_R8G8_UNORM,
                                              VK_FORMAT_R8G8_UNORM};
   static const VkFormat self_bgra[] = {VK_FORMAT_B8G8R8A8_UNORM};
   static const VkFormat self_nv12[] = {VK_FORMAT_G8_B8R8_2PLANE_420_UNORM};
   static const VkFormat self_nv12_twice[] = {VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
                                              VK_FORMAT_G8_B8R8_2PLANE_420_UNORM};
   printf("self-list R8G8_UNORM + {R8G8_UNORM}: memreq 0x%llx\n",
          (unsigned long long) query_size(VK_FORMAT_R8G8_UNORM, self_r8g8, 1));
   printf("self-list R16_UNORM  + {R16_UNORM}:  memreq 0x%llx\n",
          (unsigned long long) query_size(VK_FORMAT_R16_UNORM, self16, 1));
   printf("self-list BGRA8_UNORM + {BGRA8_UNORM}: memreq 0x%llx\n",
          (unsigned long long) query_size(VK_FORMAT_B8G8R8A8_UNORM, self_bgra,
                                          1));
   printf("self-list R8G8_UNORM + {R8G8,R8G8}: memreq 0x%llx\n",
          (unsigned long long) query_size(VK_FORMAT_R8G8_UNORM, self_r8g8_twice,
                                          2));

   /* The one family where the fix changes the answer in the permissive
    * direction: a list that repeats the base of a format the compat table does
    * not name.  p64 short-circuited the one-member spelling to "compatible"
    * but answered "not compatible" for the same set written twice, because the
    * base's own table entry is UNKNOWN.  The set is the same, so the two
    * spellings must now agree here too.
    */
   printf("self-list NV12 + {NV12}: memreq 0x%llx\n",
          (unsigned long long) query_size(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
                                          self_nv12, 1));
   printf("self-list NV12 + {NV12,NV12}: memreq 0x%llx\n",
          (unsigned long long) query_size(VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
                                          self_nv12_twice, 2));

   /* A and B describe the same format set, and so do D and E: the layout must
    * not depend on whether the base was spelled out in the list.  This uses
    * only the sizes the driver reports, so it needs no knowledge of the tile
    * or compression encoding.
    */
   for (unsigned pair = 0; pair < 2; pair++) {
      unsigned a = pair * 2, b = a + 1;
      bool same = image_sizes[a] == image_sizes[b];
      printf("%s vs %s: memreq 0x%llx vs 0x%llx - layout %s\n",
             image_names[a], image_names[b],
             (unsigned long long) image_sizes[a],
             (unsigned long long) image_sizes[b],
             same ? "AGREES" : "DIFFERS");
      if (!same)
         bad++;
   }

   VkBuffer out[4];
   VkDeviceMemory out_mem[4];
   for (unsigned i = 0; i < 4; i++)
      out[i] = make_buffer(BYTES, &out_mem[i]);

   for (unsigned i = 0; i < 4; i++)
      sample_view(i, out[i]);

   for (unsigned pair = 0; pair < 2; pair++) {
      unsigned a = pair * 2, b = a + 1;
      const uint32_t *pa, *pb;
      CHECK(vkMapMemory(device, out_mem[a], 0, VK_WHOLE_SIZE, 0,
                        (void **) &pa));
      CHECK(vkMapMemory(device, out_mem[b], 0, VK_WHOLE_SIZE, 0,
                        (void **) &pb));

      unsigned diff = 0;
      for (unsigned i = 0; i < WORDS; i++)
         if (pa[i] != pb[i])
            diff++;
      if (diff)
         for (unsigned i = 0; i < WORDS; i++)
            if (pa[i] != pb[i]) {
               printf("  first diff at (%u,%u): %08x vs %08x\n", i % W,
                      i / W, pa[i], pb[i]);
               break;
            }
      printf("%s vs %s: %u of %u words differ - %s\n",
             image_names[a], image_names[b], diff, WORDS,
             diff ? "MISMATCH" : "EXACT");
      if (diff)
         bad++;

      vkUnmapMemory(device, out_mem[a]);
      vkUnmapMemory(device, out_mem[b]);
   }

   return bad ? 1 : 0;
}
