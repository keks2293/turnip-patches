/*
 * Deterministic vkCmdBlitImage2() multi-region correctness probe.
 *
 * Turnip can emit one A2D setup for all blit regions that share aspect,
 * format and transform state.  This probe submits 16 nearest-filtered row
 * blits in one command and checks copied and untouched destination rows.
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
   const uint32_t regions = 16;
   const uint32_t row_step = 4;
   const VkDeviceSize image_size = (VkDeviceSize) width * height;

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-blit-regions-probe",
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
      .format = VK_FORMAT_R8_UNORM,
      .extent = { width, height, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage src_image, dst_image;
   CHECK(vkCreateImage(dev, &ici_img, NULL, &src_image));
   CHECK(vkCreateImage(dev, &ici_img, NULL, &dst_image));

   VkMemoryRequirements image_req;
   vkGetImageMemoryRequirements(dev, src_image, &image_req);
   VkMemoryAllocateInfo image_ai_base = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = image_req.size,
      .memoryTypeIndex = device_mem,
   };
   VkDeviceMemory src_image_mem, dst_image_mem;
   CHECK(vkAllocateMemory(dev, &image_ai_base, NULL, &src_image_mem));
   CHECK(vkAllocateMemory(dev, &image_ai_base, NULL, &dst_image_mem));
   CHECK(vkBindImageMemory(dev, src_image, src_image_mem, 0));
   CHECK(vkBindImageMemory(dev, dst_image, dst_image_mem, 0));

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = image_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer src_fill, dst_fill, readback;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &src_fill));
   CHECK(vkCreateBuffer(dev, &bci, NULL, &dst_fill));
   CHECK(vkCreateBuffer(dev, &bci, NULL, &readback));

   VkMemoryRequirements buffer_req;
   vkGetBufferMemoryRequirements(dev, src_fill, &buffer_req);
   VkMemoryAllocateInfo buffer_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = buffer_req.size,
      .memoryTypeIndex = host_mem,
   };
   VkDeviceMemory src_fill_mem, dst_fill_mem, readback_mem;
   CHECK(vkAllocateMemory(dev, &buffer_ai, NULL, &src_fill_mem));
   CHECK(vkAllocateMemory(dev, &buffer_ai, NULL, &dst_fill_mem));
   CHECK(vkAllocateMemory(dev, &buffer_ai, NULL, &readback_mem));
   CHECK(vkBindBufferMemory(dev, src_fill, src_fill_mem, 0));
   CHECK(vkBindBufferMemory(dev, dst_fill, dst_fill_mem, 0));
   CHECK(vkBindBufferMemory(dev, readback, readback_mem, 0));

   uint8_t *src_map, *dst_map, *readback_map;
   CHECK(vkMapMemory(dev, src_fill_mem, 0, VK_WHOLE_SIZE, 0, (void **) &src_map));
   CHECK(vkMapMemory(dev, dst_fill_mem, 0, VK_WHOLE_SIZE, 0, (void **) &dst_map));
   CHECK(vkMapMemory(dev, readback_mem, 0, VK_WHOLE_SIZE, 0, (void **) &readback_map));
   for (uint32_t y = 0; y < height; y++) {
      for (uint32_t x = 0; x < width; x++)
         src_map[y * width + x] = (uint8_t) ((x * 3u + y * 7u) & 0xffu);
   }
   memset(dst_map, 0xa5, (size_t) buffer_req.size);
   memset(readback_map, 0x00, (size_t) buffer_req.size);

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
      .commandBufferCount = 3,
   };
   VkCommandBuffer cbs[3];
   CHECK(vkAllocateCommandBuffers(dev, &cbai, cbs));

   CHECK(vkBeginCommandBuffer(cbs[0], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdPipelineBarrier(cbs[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        2, (VkImageMemoryBarrier[]) {
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = src_image,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              },
                           },
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = dst_image,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              },
                           },
                        });
   vkCmdCopyBufferToImage(cbs[0], src_fill, src_image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                          &(VkBufferImageCopy) {
                             .bufferRowLength = width,
                             .bufferImageHeight = height,
                             .imageSubresource = {
                                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                .layerCount = 1,
                             },
                             .imageExtent = { width, height, 1 },
                          });
   vkCmdCopyBufferToImage(cbs[0], dst_fill, dst_image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                          &(VkBufferImageCopy) {
                             .bufferRowLength = width,
                             .bufferImageHeight = height,
                             .imageSubresource = {
                                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                .layerCount = 1,
                             },
                             .imageExtent = { width, height, 1 },
                          });
   CHECK(vkEndCommandBuffer(cbs[0]));

   VkImageBlit2 blit_regions[16];
   for (uint32_t i = 0; i < regions; i++) {
      blit_regions[i] = (VkImageBlit2) {
         .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
         .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .srcOffsets = {
            { 0, (int32_t) (i * row_step), 0 },
            { (int32_t) width, (int32_t) (i * row_step + 1), 1 },
         },
         .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
         .dstOffsets = {
            { 0, (int32_t) (i * row_step), 0 },
            { (int32_t) width, (int32_t) (i * row_step + 1), 1 },
         },
      };
   }

   CHECK(vkBeginCommandBuffer(cbs[1], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdPipelineBarrier(cbs[1], VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        2, (VkImageMemoryBarrier[]) {
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = src_image,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              },
                           },
                           {
                              .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = dst_image,
                              .subresourceRange = {
                                 .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                 .levelCount = 1,
                                 .layerCount = 1,
                              },
                           },
                        });
   vkCmdBlitImage2(cbs[1], &(VkBlitImageInfo2) {
      .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
      .srcImage = src_image,
      .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .dstImage = dst_image,
      .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .regionCount = regions,
      .pRegions = blit_regions,
      .filter = VK_FILTER_NEAREST,
   });
   CHECK(vkEndCommandBuffer(cbs[1]));

   CHECK(vkBeginCommandBuffer(cbs[2], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdPipelineBarrier(cbs[2], VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = dst_image,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = 1,
                           },
                        });
   vkCmdCopyImageToBuffer(cbs[2], dst_image,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                          &(VkBufferImageCopy) {
                             .bufferRowLength = width,
                             .bufferImageHeight = height,
                             .imageSubresource = {
                                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                .layerCount = 1,
                             },
                             .imageExtent = { width, height, 1 },
                          });
   CHECK(vkEndCommandBuffer(cbs[2]));

   for (uint32_t i = 0; i < 3; i++) {
      VkSubmitInfo submit = {
         .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
         .commandBufferCount = 1,
         .pCommandBuffers = &cbs[i],
      };
      CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
      CHECK(vkQueueWaitIdle(queue));
   }

   uint32_t bad_bytes = 0;
   for (uint32_t y = 0; y < height; y++) {
      bool copied_row = y % row_step == 0 && y / row_step < regions;
      for (uint32_t x = 0; x < width; x++) {
         uint8_t expected = copied_row ? src_map[y * width + x] : 0xa5;
         bad_bytes += readback_map[y * width + x] != expected;
      }
   }

   printf("regions=%u bad_bytes=%u RESULT: %s\n", regions, bad_bytes,
          bad_bytes ? "FAIL" : "PASS");

   vkUnmapMemory(dev, src_fill_mem);
   vkUnmapMemory(dev, dst_fill_mem);
   vkUnmapMemory(dev, readback_mem);
   vkFreeCommandBuffers(dev, command_pool, 3, cbs);
   vkDestroyCommandPool(dev, command_pool, NULL);
   vkDestroyBuffer(dev, src_fill, NULL);
   vkDestroyBuffer(dev, dst_fill, NULL);
   vkDestroyBuffer(dev, readback, NULL);
   vkFreeMemory(dev, src_fill_mem, NULL);
   vkFreeMemory(dev, dst_fill_mem, NULL);
   vkFreeMemory(dev, readback_mem, NULL);
   vkDestroyImage(dev, src_image, NULL);
   vkDestroyImage(dev, dst_image, NULL);
   vkFreeMemory(dev, src_image_mem, NULL);
   vkFreeMemory(dev, dst_image_mem, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return bad_bytes ? 1 : 0;
}
