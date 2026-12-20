/* The rm/nir-offset-wrap gate: does a compute store at an element index whose
 * byte offset passes 2^32 land where (index * stride) mod 2^32 says it must?
 *
 * lower_explicit_io with offset_shift turns index * stride into
 * index * (stride >> shift) before the multiply.  The byte offset it replaces
 * is a 32-bit value and wraps; the pre-shift form keeps the bits the wrap
 * would drop unless the shifted term is masked with UINT32_MAX >> shift.
 * Unmasked, the address stays in the 2^32 class, robust buffer access drops
 * the store, and the buffer reads back zero - the shape that made Lords of
 * the Fallen 2023 (UE 5.1, Nanite cluster culling) draw one cluster over and
 * over on Turnip.
 *
 * The shader (a740-offset-wrap-comp.glsl) stores uvec2 at indices
 * 0x20000400 + k, k = 0..63.  Stride 8, so the wrapped byte offsets are
 * 8192 + 8k inside the 16 KiB buffer.  PASS means all 64 stores landed there
 * with their exact values and nothing else in the buffer moved.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "a740-offset-wrap-comp-spv.h"

#define BUF_SIZE 16384u
#define WRAP_INDEX_BASE 0x20000400u /* 2^29 + 1024 */
#define WRAPPED_BYTE_BASE 8192u     /* (WRAP_INDEX_BASE * 8) mod 2^32 */
#define N 64u

#define CHECK(x)                                                       \
   do {                                                                 \
      VkResult r_ = (x);                                                \
      if (r_ != VK_SUCCESS) {                                           \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, \
                 #x, (int)r_);                                          \
         exit(1);                                                       \
      }                                                                \
   } while (0)

int
main(void)
{
   VkInstance inst;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo){
             .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
         },
         NULL, &inst));

   uint32_t nd = 8;
   VkPhysicalDevice pds[8] = {0};
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, pds));
   VkPhysicalDevice pd = pds[0];
   for (uint32_t i = 0; i < nd; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(pds[i], &p);
      if (strcmp(p.deviceName, "Turnip Adreno (TM) 740") == 0) {
         pd = pds[i];
         break;
      }
   }
   VkPhysicalDeviceProperties prop;
   vkGetPhysicalDeviceProperties(pd, &prop);
   printf("device: %s (vendor %04x device %04x)\n", prop.deviceName,
          prop.vendorID, prop.deviceID);

   uint32_t nq = 8;
   VkQueueFamilyProperties qfp[8] = {0};
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qfp);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++)
      if (qfp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
         qf = i;
         break;
      }
   if (qf == UINT32_MAX) {
      fprintf(stderr, "FATAL: no compute queue\n");
      return 1;
   }

   VkDevice dev;
   float prio = 1.0f;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo){
                             .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .queueCreateInfoCount = 1,
                             .pQueueCreateInfos =
                                &(VkDeviceQueueCreateInfo){
                                   .sType =
                                      VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = qf,
                                   .queueCount = 1,
                                   .pQueuePriorities = &prio,
                                },
                         },
                         NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){
                                  .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags =
                                     VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                  .queueFamilyIndex = qf,
                              },
                              NULL, &pool));
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){
                                           .sType =
                                              VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                           .commandPool = pool,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                           .commandBufferCount = 1,
                                       },
                                       &cb));

   VkBuffer buf;
   VkDeviceMemory mem;
   CHECK(vkCreateBuffer(dev, &(VkBufferCreateInfo){
                              .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = BUF_SIZE,
                              .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                          },
                          NULL, &buf));
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, buf, &req);
   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t mem_type = UINT32_MAX;
   VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
      if ((req.memoryTypeBits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & want) == want) {
         mem_type = i;
         break;
      }
   if (mem_type == UINT32_MAX) {
      fprintf(stderr, "FATAL: no host-visible memory type\n");
      return 1;
   }
   CHECK(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){
                               .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size,
                               .memoryTypeIndex = mem_type,
                           },
                           NULL, &mem));
   CHECK(vkBindBufferMemory(dev, buf, mem, 0));
   void *map;
   CHECK(vkMapMemory(dev, mem, 0, BUF_SIZE, 0, &map));
   memset(map, 0, BUF_SIZE);

   VkDescriptorSetLayout dsl;
   VkDescriptorSetLayoutBinding binding = {
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = 1,
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
   };
   CHECK(vkCreateDescriptorSetLayout(dev, &(VkDescriptorSetLayoutCreateInfo){
                                              .sType =
                                                 VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                              .bindingCount = 1,
                                              .pBindings = &binding,
                                          },
                                          NULL, &dsl));
   VkPipelineLayout pl;
   CHECK(vkCreatePipelineLayout(dev, &(VkPipelineLayoutCreateInfo){
                                         .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                         .setLayoutCount = 1,
                                         .pSetLayouts = &dsl,
                                     },
                                     NULL, &pl));
   VkDescriptorSet ds;
   /* One-shot pool for the single set below. */
   VkDescriptorPool dp;
   CHECK(vkCreateDescriptorPool(dev, &(VkDescriptorPoolCreateInfo){
                                         .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                         .maxSets = 1,
                                         .poolSizeCount = 1,
                                         .pPoolSizes =
                                            &(VkDescriptorPoolSize){
                                               .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                               .descriptorCount = 1,
                                           },
                                     },
                                     NULL, &dp));
   CHECK(vkAllocateDescriptorSets(dev, &(VkDescriptorSetAllocateInfo){
                                           .sType =
                                              VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                           .descriptorPool = dp,
                                           .descriptorSetCount = 1,
                                           .pSetLayouts = &dsl,
                                       },
                                       &ds));
   VkDescriptorBufferInfo dbi = {
      .buffer = buf,
      .offset = 0,
      .range = BUF_SIZE,
   };
   VkWriteDescriptorSet wds = {
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = ds,
      .dstBinding = 0,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .pBufferInfo = &dbi,
   };
   vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

   VkShaderModule sm;
   CHECK(vkCreateShaderModule(dev, &(VkShaderModuleCreateInfo){
                                       .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = sizeof(a740_offset_wrap_comp_spv),
                                       .pCode = a740_offset_wrap_comp_spv,
                                   },
                                   NULL, &sm));
   VkPipeline pipe;
   CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1,
                                   &(VkComputePipelineCreateInfo){
                                       .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage =
                                          {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                           .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                           .module = sm,
                                           .pName = "main"},
                                       .layout = pl,
                                   },
                                   NULL, &pipe));

   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
                                      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                  }));
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
   vkCmdDispatch(cb, 1, 1, 1);
   CHECK(vkEndCommandBuffer(cb));

   VkFence fam;
   CHECK(vkCreateFence(dev, &(VkFenceCreateInfo){
                                .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                            },
                            NULL, &fam));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, fam));
   CHECK(vkWaitForFences(dev, 1, &fam, VK_TRUE, 30000000000ull));
   (void)fam;

   uint32_t *u = (uint32_t *)map;
   uint32_t landed = 0, first_bad = UINT32_MAX;
   for (uint32_t k = 0; k < N; k++) {
      uint32_t byte_off = WRAPPED_BYTE_BASE + 8u * k;
      uint32_t lo = u[byte_off / 4], hi = u[byte_off / 4 + 1];
      if (lo == 0x00001000u + k && hi == 0x0b160000u + k)
         landed++;
      else if (first_bad == UINT32_MAX)
         first_bad = k;
   }
   uint32_t stray = 0;
   for (uint32_t byte_off = 0; byte_off < BUF_SIZE; byte_off += 4) {
      uint32_t in_expected =
         byte_off >= WRAPPED_BYTE_BASE &&
         byte_off < WRAPPED_BYTE_BASE + 8u * N;
      if (!in_expected && u[byte_off / 4] != 0)
         stray++;
   }

   printf("store indices %u..%u (uvec2[], stride 8): unwrapped byte offsets "
          "pass 2^32; wrapped targets %u..%u\n",
          WRAP_INDEX_BASE, WRAP_INDEX_BASE + N - 1, WRAPPED_BYTE_BASE,
          WRAPPED_BYTE_BASE + 8u * N - 1);
   printf("landed=%u/%u", landed, N);
   if (first_bad != UINT32_MAX)
      printf(" first_bad=k%u", first_bad);
   printf(" stray_nonzero_dwords=%u\n", stray);
   printf(landed == N && stray == 0
              ? "RESULT: PASS - all 64 wrapped stores landed with exact values\n"
              : "RESULT: FAIL - wrapped stores did not land (robust buffer "
                "access dropped them, or they landed wrong)\n");

   vkDestroyPipeline(dev, pipe, NULL);
   vkDestroyShaderModule(dev, sm, NULL);
   vkDestroyPipelineLayout(dev, pl, NULL);
   vkDestroyDescriptorSetLayout(dev, dsl, NULL);
   vkDestroyDescriptorPool(dev, dp, NULL);
   vkDestroyFence(dev, fam, NULL);
   vkFreeCommandBuffers(dev, pool, 1, &cb);
   vkDestroyCommandPool(dev, pool, NULL);
   vkUnmapMemory(dev, mem);
   vkFreeMemory(dev, mem, NULL);
   vkDestroyBuffer(dev, buf, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return landed == N && stray == 0 ? 0 : 1;
}
