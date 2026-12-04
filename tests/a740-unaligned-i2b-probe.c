/*
 * A narrow vkCmdCopyImageToBuffer() probe for unaligned 64-byte destinations.
 *
 * Turnip normally emits one CP_BLIT per row when the destination VA or pitch
 * is not 64-byte aligned: it aligns the buffer base down and shifts the
 * destination X by the alignment offset.  When the pitch is already 64-byte
 * aligned, that X offset is the same for every row, so a single multi-row
 * blit should reproduce the same bytes.  The 0022 candidate takes that fast
 * path; this probe checks it against the per-row fallback.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 256
#define H 256
#define BPP 4

#define CHECK(x)                                                            \
   do {                                                                     \
      VkResult r_ = (x);                                                    \
      if (r_ != VK_SUCCESS) {                                               \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,      \
                 #x, (int) r_);                                             \
         exit(1);                                                           \
      }                                                                     \
   } while (0)

static uint32_t
pattern(uint32_t x, uint32_t y)
{
   return 0xa0000000u | (y << 16) | x;
}

int
main(void)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-unaligned-i2b-probe",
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
   VkPhysicalDevice *devices = malloc(nd * sizeof(*devices));
   CHECK(vkEnumeratePhysicalDevices(inst, &nd, devices));
   if (!nd)
      return 1;
   VkPhysicalDevice pd = devices[0];
   free(devices);

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("device: %s (vendor 0x%04x, chip_id 0x%08x)\n", props.deviceName,
          props.vendorID, props.deviceID);

   uint32_t nq = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
   VkQueueFamilyProperties *queues = malloc(nq * sizeof(*queues));
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, queues);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < nq; i++) {
      if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   }
   free(queues);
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
   uint32_t host_mem = UINT32_MAX, device_mem = UINT32_MAX;
   for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      VkMemoryPropertyFlags flags = mp.memoryTypes[i].propertyFlags;
      if (host_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
          (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         host_mem = i;
      if (device_mem == UINT32_MAX &&
          (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         device_mem = i;
   }
   if (host_mem == UINT32_MAX || device_mem == UINT32_MAX)
      return 1;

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

   const VkDeviceSize fill_size = (VkDeviceSize) W * H * BPP;
   const VkDeviceSize readback_size = 8 * 1024 * 1024;
   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = fill_size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   VkBuffer fill;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &fill));
   bci.size = readback_size;
   VkBuffer readback;
   CHECK(vkCreateBuffer(dev, &bci, NULL, &readback));

   VkDeviceMemory fill_mem, readback_mem;
   VkMemoryRequirements req;
   vkGetBufferMemoryRequirements(dev, fill, &req);
   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = req.size,
      .memoryTypeIndex = host_mem,
   };
   CHECK(vkAllocateMemory(dev, &mai, NULL, &fill_mem));
   CHECK(vkBindBufferMemory(dev, fill, fill_mem, 0));
   vkGetBufferMemoryRequirements(dev, readback, &req);
   mai.allocationSize = req.size;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &readback_mem));
   CHECK(vkBindBufferMemory(dev, readback, readback_mem, 0));

   void *fill_ptr, *readback_ptr;
   CHECK(vkMapMemory(dev, fill_mem, 0, VK_WHOLE_SIZE, 0, &fill_ptr));
   CHECK(vkMapMemory(dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &readback_ptr));
   uint32_t *fill_words = fill_ptr;
   for (uint32_t y = 0; y < H; y++)
      for (uint32_t x = 0; x < W; x++)
         fill_words[y * W + x] = pattern(x, y);
   memset(readback_ptr, 0, (size_t) readback_size);

   VkImageCreateInfo image_ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };
   VkImage image;
   CHECK(vkCreateImage(dev, &image_ci, NULL, &image));
   vkGetImageMemoryRequirements(dev, image, &req);
   mai.allocationSize = req.size;
   mai.memoryTypeIndex = device_mem;
   VkDeviceMemory image_mem;
   CHECK(vkAllocateMemory(dev, &mai, NULL, &image_mem));
   CHECK(vkBindImageMemory(dev, image, image_mem, 0));

   CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
   }));

   VkImageMemoryBarrier barrier = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image,
      .subresourceRange = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseMipLevel = 0, .levelCount = 1,
                            .baseArrayLayer = 0, .layerCount = 1 },
      .srcAccessMask = 0,
      .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
   };
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);

   VkBufferImageCopy copy = {
      .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                            .baseArrayLayer = 0, .layerCount = 1 },
      .imageExtent = { W, H, 1 },
   };
   vkCmdCopyBufferToImage(cb, fill, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                          1, &copy);

   barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &barrier);

   /* Keep the three destinations disjoint: overlapping writes would make the
    * comparison depend on submission order instead of the copy path.
    */
   const VkDeviceSize slot = (VkDeviceSize) W * H * BPP + 64;
   struct {
      const char *name;
      VkDeviceSize offset;
      uint32_t row_length;
   } cases[] = {
      { "aligned",       0, 256 },
      { "unaligned-va",  slot + 4, 256 },
      { "unaligned-both", 2 * slot + 4, 260 },
   };
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      VkBufferImageCopy out = {
         .bufferOffset = cases[i].offset,
         .bufferRowLength = cases[i].row_length,
         .imageSubresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                               .baseArrayLayer = 0, .layerCount = 1 },
         .imageExtent = { W, H, 1 },
      };
      vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback, 1, &out);
   }

   CHECK(vkEndCommandBuffer(cb));
   VkSubmitInfo si = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   int failures = 0;
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint8_t *base = (const uint8_t *) readback_ptr + cases[i].offset;
      uint32_t bad = 0;
      for (uint32_t y = 0; y < H; y++) {
         const uint32_t *row = (const uint32_t *) (base + y * cases[i].row_length * BPP);
         for (uint32_t x = 0; x < W; x++) {
            if (row[x] != pattern(x, y)) {
               if (bad < 3)
                  printf("  %s mismatch x=%u y=%u got=0x%08x want=0x%08x\n",
                         cases[i].name, x, y, row[x], pattern(x, y));
               bad++;
            }
         }
      }
      printf("%s: bad=%u => %s\n", cases[i].name, bad, bad ? "FAIL" : "PASS");
      failures |= bad != 0;
   }

   printf("RESULT: %s\n", failures ? "FAIL" : "PASS");

   vkUnmapMemory(dev, readback_mem);
   vkUnmapMemory(dev, fill_mem);
   vkDestroyBuffer(dev, readback, NULL);
   vkDestroyBuffer(dev, fill, NULL);
   vkFreeMemory(dev, readback_mem, NULL);
   vkFreeMemory(dev, fill_mem, NULL);
   vkDestroyImage(dev, image, NULL);
   vkFreeMemory(dev, image_mem, NULL);
   vkDestroyCommandPool(dev, pool, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return failures != 0;
}
