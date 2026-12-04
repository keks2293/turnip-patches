/*
 * Deterministic multi-layer slow GMEM store correctness probe.
 *
 * An unaligned render area forces turnip's GMEM store through CP_BLIT.  The
 * invariant A2D setup state is identical for every layer, so it can be emitted
 * once instead of once per layer.  This probe renders to four layers with
 * distinct clear colors inside a 13x11 render area and verifies both the
 * cleared pixels and the untouched pixels outside the render area.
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
   const uint32_t width = 64;
   const uint32_t height = 64;
   const uint32_t layers = 4;
   const uint32_t area_w = 13;
   const uint32_t area_h = 11;
   const VkDeviceSize image_size = (VkDeviceSize) width * height * layers;

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-gmem-store-layers-probe",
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

   VkImageCreateInfo image_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8_UNORM,
      .extent = { width, height, 1 },
      .mipLevels = 1,
      .arrayLayers = layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(dev, &image_ci, NULL, &image));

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

   VkBufferCreateInfo buffer_ci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = image_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer fill, readback;
   CHECK(vkCreateBuffer(dev, &buffer_ci, NULL, &fill));
   CHECK(vkCreateBuffer(dev, &buffer_ci, NULL, &readback));

   VkMemoryRequirements buffer_req;
   vkGetBufferMemoryRequirements(dev, fill, &buffer_req);
   VkMemoryAllocateInfo buffer_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = buffer_req.size,
      .memoryTypeIndex = host_mem,
   };
   VkDeviceMemory fill_mem, readback_mem;
   CHECK(vkAllocateMemory(dev, &buffer_ai, NULL, &fill_mem));
   CHECK(vkAllocateMemory(dev, &buffer_ai, NULL, &readback_mem));
   CHECK(vkBindBufferMemory(dev, fill, fill_mem, 0));
   CHECK(vkBindBufferMemory(dev, readback, readback_mem, 0));

   uint8_t *fill_map, *readback_map;
   CHECK(vkMapMemory(dev, fill_mem, 0, VK_WHOLE_SIZE, 0, (void **) &fill_map));
   CHECK(vkMapMemory(dev, readback_mem, 0, VK_WHOLE_SIZE, 0, (void **) &readback_map));
   memset(fill_map, 0xa5, (size_t) buffer_req.size);
   memset(readback_map, 0x00, (size_t) buffer_req.size);

   VkImageViewCreateInfo view_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
      .format = VK_FORMAT_R8_UNORM,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .levelCount = 1,
         .layerCount = layers,
      },
   };
   VkImageView view;
   CHECK(vkCreateImageView(dev, &view_ci, NULL, &view));

   VkAttachmentDescription attachment = {
      .format = VK_FORMAT_R8_UNORM,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkAttachmentReference color_ref = {
      .attachment = 0,
      .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
   };
   VkSubpassDescription subpass = {
      .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_ref,
   };
   VkRenderPassCreateInfo rp_ci = {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &attachment,
      .subpassCount = 1,
      .pSubpasses = &subpass,
   };
   VkRenderPass render_pass;
   CHECK(vkCreateRenderPass(dev, &rp_ci, NULL, &render_pass));

   VkFramebufferCreateInfo fb_ci = {
      .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
      .renderPass = render_pass,
      .attachmentCount = 1,
      .pAttachments = &view,
      .width = width,
      .height = height,
      .layers = layers,
   };
   VkFramebuffer framebuffer;
   CHECK(vkCreateFramebuffer(dev, &fb_ci, NULL, &framebuffer));

   VkCommandPoolCreateInfo pool_ci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pool_ci, NULL, &pool));
   VkCommandBufferAllocateInfo cb_ai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 3,
   };
   VkCommandBuffer cbs[3];
   CHECK(vkAllocateCommandBuffers(dev, &cb_ai, cbs));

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
                           .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = layers,
                           },
                        });
   vkCmdCopyBufferToImage(cbs[0], fill, image,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                          &(VkBufferImageCopy) {
                             .bufferRowLength = width,
                             .bufferImageHeight = height,
                             .imageSubresource = {
                                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                .layerCount = layers,
                             },
                             .imageExtent = { width, height, 1 },
                          });
   vkCmdPipelineBarrier(cbs[0], VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                        0, NULL, 0, NULL,
                        1, &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = layers,
                           },
                        });
   CHECK(vkEndCommandBuffer(cbs[0]));

   CHECK(vkBeginCommandBuffer(cbs[1], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdBeginRenderPass(cbs[1], &(VkRenderPassBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
      .renderPass = render_pass,
      .framebuffer = framebuffer,
      .renderArea = { { 0, 0 }, { area_w, area_h } },
      .clearValueCount = 0,
      .pClearValues = NULL,
   }, VK_SUBPASS_CONTENTS_INLINE);
   for (uint32_t i = 0; i < layers; i++) {
      float value = (float) (32 * (i + 1)) / 255.0f;
      vkCmdClearAttachments(cbs[1], 1, &(VkClearAttachment) {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .colorAttachment = 0,
         .clearValue = { .color = { .float32 = { value, 0.f, 0.f, 1.f } } },
      }, 1, &(VkClearRect) {
         .rect = { { 0, 0 }, { area_w, area_h } },
         .baseArrayLayer = i,
         .layerCount = 1,
      });
   }
   vkCmdEndRenderPass(cbs[1]);
   vkCmdPipelineBarrier(cbs[1], VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &(VkImageMemoryBarrier) {
                           .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                           .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                           .image = image,
                           .subresourceRange = {
                              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                              .levelCount = 1,
                              .layerCount = layers,
                           },
                        });
   CHECK(vkEndCommandBuffer(cbs[1]));

   CHECK(vkBeginCommandBuffer(cbs[2], &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   for (uint32_t i = 0; i < layers; i++) {
      vkCmdCopyImageToBuffer(cbs[2], image,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1,
                             &(VkBufferImageCopy) {
                                .bufferOffset = (VkDeviceSize) i * width * height,
                                .bufferRowLength = width,
                                .bufferImageHeight = height,
                                .imageSubresource = {
                                   .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                   .baseArrayLayer = i,
                                   .layerCount = 1,
                                },
                                .imageExtent = { width, height, 1 },
                             });
   }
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
   for (uint32_t l = 0; l < layers; l++) {
      uint8_t expected_clear = (uint8_t) (32 * (l + 1));
      for (uint32_t y = 0; y < height; y++) {
         for (uint32_t x = 0; x < width; x++) {
            uint8_t got = readback_map[l * width * height + y * width + x];
            uint8_t want = (x < area_w && y < area_h) ? expected_clear : 0xa5;
            if (got > want ? got - want > 1 : want - got > 1)
               bad_bytes++;
         }
      }
   }

   printf("layers=%u render_area=%ux%u bad_bytes=%u RESULT: %s\n", layers,
          area_w, area_h, bad_bytes, bad_bytes ? "FAIL" : "PASS");

   vkUnmapMemory(dev, fill_mem);
   vkUnmapMemory(dev, readback_mem);
   vkFreeCommandBuffers(dev, pool, 3, cbs);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyFramebuffer(dev, framebuffer, NULL);
   vkDestroyRenderPass(dev, render_pass, NULL);
   vkDestroyImageView(dev, view, NULL);
   vkDestroyBuffer(dev, fill, NULL);
   vkDestroyBuffer(dev, readback, NULL);
   vkFreeMemory(dev, fill_mem, NULL);
   vkFreeMemory(dev, readback_mem, NULL);
   vkDestroyImage(dev, image, NULL);
   vkFreeMemory(dev, image_mem, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return bad_bytes ? 1 : 0;
}
