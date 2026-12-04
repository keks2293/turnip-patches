/*
 * Deterministic out-of-renderpass depth clear probe for the A740 LRZ slow
 * clear path.  TU_DEBUG=nolrzfc forces vkCmdClearDepthStencilImage() down the
 * path that writes both double-buffered LRZ planes with two A2D blits.  The
 * candidate emits the common A2D setup and clear value once instead of once
 * per plane.
 *
 * The probe clears a D32_SFLOAT image, copies it to a host-visible buffer and
 * checks every depth word.  RD packet counts are collected separately from
 * the clear submit.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

int
main(void)
{
   const uint32_t width = 256;
   const uint32_t height = 256;
   const float clear_depth = 0.25f;

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-lrz-clear-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };
   VkInstance inst;
   CHECK(vkCreateInstance(&ici, NULL, &inst));

   uint32_t nd = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, NULL));
   if (!nd)
      return 1;
   VkPhysicalDevice devices[8];
   if (nd > 8)
      nd = 8;
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, devices));
   VkPhysicalDevice pd = devices[0];

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("device: %s (vendor 0x%04x, chip_id 0x%08x)\n", props.deviceName,
          props.vendorID, props.deviceID);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties queues[16];
   if (nq > 16)
      nq = 16;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }
   if (qf == UINT32_MAX)
      return 1;

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = qf,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };
   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   VkQueue queue;
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkPhysicalDeviceMemoryProperties mp;
   vkGetPhysicalDeviceMemoryProperties(pd, &mp);
   uint32_t device_mem = UINT32_MAX;
   uint32_t host_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if (device_mem == UINT32_MAX && (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         device_mem = i;
      if (host_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         host_mem = i;
   }
   if (device_mem == UINT32_MAX || host_mem == UINT32_MAX)
      return 1;

   VkImageCreateInfo ici_img = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_D32_SFLOAT,
      .extent = { width, height, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(dev, &ici_img, NULL, &image));

   VkMemoryRequirements image_req;
   vkGetImageMemoryRequirements(dev, image, &image_req);
   VkMemoryAllocateInfo image_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = image_req.size,
      .memoryTypeIndex = device_mem,
   };
   VkDeviceMemory image_mem;
   CHECK(vkAllocateMemory(dev, &image_ai, NULL, &image_mem));
   CHECK(vkBindImageMemory(dev, image, image_mem, 0));

   const VkDeviceSize buffer_size = (VkDeviceSize) width * height * 4;
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = buffer_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer buffer;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &buffer));

   VkMemoryRequirements buffer_req;
   vkGetBufferMemoryRequirements(dev, buffer, &buffer_req);
   VkMemoryAllocateInfo buffer_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = buffer_req.size,
      .memoryTypeIndex = host_mem,
   };
   VkDeviceMemory buffer_mem;
   CHECK(vkAllocateMemory(dev, &buffer_ai, NULL, &buffer_mem));
   CHECK(vkBindBufferMemory(dev, buffer, buffer_mem, 0));

   void *map;
   CHECK(vkMapMemory(dev, buffer_mem, 0, VK_WHOLE_SIZE, 0, &map));
   memset(map, 0xa5, (size_t) buffer_req.size);

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool command_pool;
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &command_pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = command_pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 2,
   };
   VkCommandBuffer cbs[2];
   CHECK(vkAllocateCommandBuffers(dev, &cbai, cbs));

   CHECK(vkBeginCommandBuffer(cbs[0], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdPipelineBarrier(cbs[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                           .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                              .levelCount = 1,
                              .layerCount = 1,
                           },
                        });
   VkClearDepthStencilValue clear_value = { .depth = clear_depth, .stencil = 0 };
   vkCmdClearDepthStencilImage(cbs[0], image, VK_IMAGE_LAYOUT_GENERAL,
                               &clear_value, 1,
                               &(VkImageSubresourceRange) {
                                  .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                  .levelCount = 1,
                                  .layerCount = 1,
                               });
   CHECK(vkEndCommandBuffer(cbs[0]));

   CHECK(vkBeginCommandBuffer(cbs[1], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdPipelineBarrier(cbs[1], VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                           .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                              .levelCount = 1,
                              .layerCount = 1,
                           },
                        });
   vkCmdCopyImageToBuffer(cbs[1], image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          buffer, 1,
                          &(VkBufferImageCopy) {
                             .bufferOffset = 0,
                             .bufferRowLength = width,
                             .bufferImageHeight = height,
                             .imageSubresource = {
                                .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                .mipLevel = 0,
                                .baseArrayLayer = 0,
                                .layerCount = 1,
                             },
                             .imageOffset = { 0, 0, 0 },
                             .imageExtent = { width, height, 1 },
                          });
   CHECK(vkEndCommandBuffer(cbs[1]));

   for (uint32_t i = 0; i < 2; i++) {
      VkSubmitInfo submit = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cbs[i],
      };
      CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
   }

   uint32_t expected;
   memcpy(&expected, &clear_depth, sizeof(expected));
   uint32_t *words = map;
   uint32_t bad_words = 0;
   for (uint32_t i = 0; i < width * height; i++)
      bad_words += words[i] != expected;

   printf("depth_bits=0x%08x bad_words=%u RESULT: %s\n", expected, bad_words,
          bad_words ? "FAIL" : "PASS");

   vkUnmapMemory(dev, buffer_mem);
   vkFreeCommandBuffers(dev, command_pool, 2, cbs);
   vkDestroyCommandPool(dev, command_pool, NULL);
   vkDestroyBuffer(dev, buffer, NULL);
   vkFreeMemory(dev, buffer_mem, NULL);
   vkDestroyImage(dev, image, NULL);
   vkFreeMemory(dev, image_mem, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return bad_words ? 1 : 0;
}
