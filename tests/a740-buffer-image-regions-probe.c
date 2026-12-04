/*
 * Deterministic multi-region buffer<->image setup hoist probe.
 *
 * One vkCmdCopyBufferToImage2() and one vkCmdCopyImageToBuffer2() each carry
 * REGIONS rows.  They share one image, one aspect and no transform, so the
 * A2D setup and teardown are invariant across every region.  The candidate
 * emits them once per command instead of once per region.
 *
 * REGIONS defaults to 16.  UNALIGNED=1 uses a 255-pixel row and a 4-byte
 * buffer offset so the image->buffer path also exercises the unaligned-store
 * flush; UNALIGNED=0 uses 256-pixel, 64-byte-aligned rows.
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
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,       \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

static uint32_t
env_u32(const char *name, uint32_t fallback)
{
   const char *value = getenv(name);
   if (!value || !*value)
      return fallback;
   char *end = NULL;
   unsigned long parsed = strtoul(value, &end, 10);
   if (end == value || *end || parsed == 0 || parsed > 1024)
      return fallback;
   return (uint32_t) parsed;
}

static uint32_t
find_mem_type(VkPhysicalDeviceMemoryProperties *mp, VkMemoryRequirements *req)
{
   for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp->memoryTypes[i].propertyFlags;
      if ((req->memoryTypeBits & (1u << i)) &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         return i;
   }
   return UINT32_MAX;
}

int
main(void)
{
   const uint32_t regions = env_u32("REGIONS", 16);
   const bool unaligned = env_u32("UNALIGNED", 1) != 0;
   const uint32_t width = unaligned ? 255 : 256;
   const uint32_t pitch = width * 4;
   const VkDeviceSize buf_offset = unaligned ? 4 : 0;
   const VkDeviceSize buf_size = buf_offset + (VkDeviceSize) regions * pitch + 128;

   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-buffer-image-regions-probe",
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

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = buf_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer src, dst;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &src));
   CHECK(vkCreateBuffer(dev, &bci, NULL, &dst));

   VkMemoryRequirements buf_req;
   vkGetBufferMemoryRequirements(dev, src, &buf_req);
   uint32_t buf_mem_type = find_mem_type(&mp, &buf_req);
   if (buf_mem_type == UINT32_MAX)
      return 1;

   VkMemoryAllocateInfo buf_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = buf_req.size,
      .memoryTypeIndex = buf_mem_type,
   };
   VkDeviceMemory src_mem, dst_mem;
   CHECK(vkAllocateMemory(dev, &buf_ai, NULL, &src_mem));
   CHECK(vkAllocateMemory(dev, &buf_ai, NULL, &dst_mem));
   CHECK(vkBindBufferMemory(dev, src, src_mem, 0));
   CHECK(vkBindBufferMemory(dev, dst, dst_mem, 0));

   uint8_t *src_map, *dst_map;
   CHECK(vkMapMemory(dev, src_mem, 0, VK_WHOLE_SIZE, 0, (void **) &src_map));
   CHECK(vkMapMemory(dev, dst_mem, 0, VK_WHOLE_SIZE, 0, (void **) &dst_map));
   memset(src_map, 0xa5, (size_t) buf_req.size);
   memset(dst_map, 0xa5, (size_t) buf_req.size);
   for (uint32_t i = 0; i < regions; i++) {
      uint8_t *row = src_map + buf_offset + (size_t) i * pitch;
      for (uint32_t j = 0; j < pitch; j++)
         row[j] = (uint8_t) ((i * 31u + j * 17u) & 0xffu);
   }

   VkImageCreateInfo ii = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { width, regions, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_LINEAR,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
   };
   VkImage image;
   CHECK(vkCreateImage(dev, &ii, NULL, &image));

   VkMemoryRequirements img_req;
   vkGetImageMemoryRequirements(dev, image, &img_req);
   uint32_t img_mem_type = find_mem_type(&mp, &img_req);
   if (img_mem_type == UINT32_MAX)
      return 1;
   VkMemoryAllocateInfo img_ai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = img_req.size,
      .memoryTypeIndex = img_mem_type,
   };
   VkDeviceMemory img_mem;
   CHECK(vkAllocateMemory(dev, &img_ai, NULL, &img_mem));
   CHECK(vkBindImageMemory(dev, image, img_mem, 0));

   VkCommandPoolCreateInfo pci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   };
   VkCommandPool pool;
   CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkCommandBuffer cb;
   CHECK(vkAllocateCommandBuffers(dev, &cbai, &cb));

   VkBufferImageCopy2 *b2i = calloc(regions, sizeof(*b2i));
   VkBufferImageCopy2 *i2b = calloc(regions, sizeof(*i2b));
   if (!b2i || !i2b)
      return 1;
   for (uint32_t i = 0; i < regions; i++) {
      VkBufferImageCopy2 copy = {
         .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
         .bufferOffset = buf_offset + (VkDeviceSize) i * pitch,
         .bufferRowLength = width,
         .bufferImageHeight = 1,
         .imageSubresource = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = 1,
         },
         .imageOffset = { .x = 0, .y = (int32_t) i, .z = 0 },
         .imageExtent = { width, 1, 1 },
      };
      b2i[i] = copy;
      i2b[i] = copy;
   }

   VkCopyBufferToImageInfo2 b2i_info = {
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
      .srcBuffer = src,
      .dstImage = image,
      .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .regionCount = regions,
      .pRegions = b2i,
   };
   VkCopyImageToBufferInfo2 i2b_info = {
      .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
      .srcImage = image,
      .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .dstBuffer = dst,
      .regionCount = regions,
      .pRegions = i2b,
   };
   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
   };

   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   }));
   vkCmdCopyBufferToImage2(cb, &b2i_info);
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                        1, &barrier);
   vkCmdCopyImageToBuffer2(cb, &i2b_info);
   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   uint64_t bad_rows = 0, bad_prefix = 0, bad_tail = 0;
   for (uint32_t i = 0; i < buf_offset; i++)
      bad_prefix += dst_map[i] != 0xa5;
   for (VkDeviceSize i = buf_offset + (VkDeviceSize) regions * pitch;
        i < buf_req.size; i++)
      bad_tail += dst_map[i] != 0xa5;
   for (uint32_t i = 0; i < regions; i++) {
      const uint8_t *s = src_map + buf_offset + (size_t) i * pitch;
      const uint8_t *d = dst_map + buf_offset + (size_t) i * pitch;
      for (uint32_t j = 0; j < pitch; j++)
         bad_rows += s[j] != d[j];
   }

   printf("regions=%u width=%u pitch=%u buf_offset=%llu\n", regions, width,
          pitch, (unsigned long long) buf_offset);
   printf("bad_rows=%llu bad_prefix=%llu bad_tail=%llu => %s\n",
          (unsigned long long) bad_rows, (unsigned long long) bad_prefix,
          (unsigned long long) bad_tail,
          bad_rows == 0 && bad_prefix == 0 && bad_tail == 0 ? "PASS" : "FAIL");
   printf("RESULT: %s\n",
          bad_rows == 0 && bad_prefix == 0 && bad_tail == 0 ? "PASS" : "FAIL");

   free(i2b);
   free(b2i);
   vkDestroyImage(dev, image, NULL);
   vkFreeMemory(dev, img_mem, NULL);
   vkDestroyBuffer(dev, dst, NULL);
   vkDestroyBuffer(dev, src, NULL);
   vkFreeMemory(dev, dst_mem, NULL);
   vkFreeMemory(dev, src_mem, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return bad_rows == 0 && bad_prefix == 0 && bad_tail == 0 ? 0 : 1;
}
