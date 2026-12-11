/*
 * Two legal binds to VK_NULL_HANDLE memory, which is how a sparse resource is
 * unbound.
 *
 *   vkBindBufferMemory2(buffer, VK_NULL_HANDLE)  - VUID-VkBindBufferMemoryInfo-memory-01034
 *   vkBindImageMemory2(image, VK_NULL_HANDLE)    - VUID-VkBindImageMemoryInfo-memory-01054
 *
 * Both killed the driver before the fixes: the buffer path reported
 * buffer->bo->iova after the branch that sets bo to NULL, and the image path
 * fell into the swapchain branch, where wsi_common_get_memory() gets a NULL
 * swapchain. Marks are printed so a crash says which bind died.
 *
 * Usage: a740-sparse-unbind-probe [ext|noext]   (ext enables
 * VK_EXT_device_address_binding_report, to show the report call is not what
 * crashes: C evaluates its arguments before it can return early)
 *
 * Exit 0 means both binds were accepted; the client would have died otherwise.
 */

#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(x)                                                              \
   do {                                                                       \
      VkResult r_ = (x);                                                      \
      if (r_ != VK_SUCCESS) {                                                 \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__, #x,    \
                 (int) r_);                                                   \
         exit(1);                                                             \
      }                                                                       \
   } while (0)

int
main(int argc, char **argv)
{
   bool want_ext = !(argc > 1 && strcmp(argv[1], "noext") == 0);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-sparse-unbind-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance instance;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app,
   }, NULL, &instance));

   /* Ask for the count first.  With `pd_count = 1` and a one-element array, a host
    * that shows more than one physical device makes vkEnumeratePhysicalDevices return
    * VK_INCOMPLETE (5) - a success code CHECK treats as fatal - so the probe died on
    * any second ICD (lavapipe, a second render node) rather than on the driver under
    * test.  results/test-p78-ship.log sec. 1.
    */
   uint32_t pd_count = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &pd_count, NULL));
   if (!pd_count) {
      fprintf(stderr, "FATAL no Vulkan device\n");
      return 1;
   }
   VkPhysicalDevice pds[64];
   if (pd_count > 64)
      pd_count = 64;
   VkResult r = vkEnumeratePhysicalDevices(instance, &pd_count, pds);
   if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
      fprintf(stderr, "FATAL vkEnumeratePhysicalDevices -> %d, %u devices\n", r,
              (unsigned) pd_count);
      return 1;
   }
   if (!pd_count) {
      fprintf(stderr, "FATAL vkEnumeratePhysicalDevices -> %d, 0 devices\n", r);
      return 1;
   }
   printf("devices=%u\n", (unsigned) pd_count);
   VkPhysicalDevice pd = pds[0];

   VkPhysicalDeviceFeatures features;
   vkGetPhysicalDeviceFeatures(pd, &features);
   if (!features.sparseBinding) {
      fprintf(stderr, "SKIP sparseBinding not advertised\n");
      return 0;
   }

   uint32_t ext_count = 0;
   vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_count, NULL);
   VkExtensionProperties *exts = calloc(ext_count, sizeof(*exts));
   if (!exts)
      return 1;
   vkEnumerateDeviceExtensionProperties(pd, NULL, &ext_count, exts);
   bool has_report = false;
   for (uint32_t i = 0; i < ext_count; i++)
      if (strcmp(exts[i].extensionName,
                 VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME) == 0)
         has_report = true;
   free(exts);
   want_ext = want_ext && has_report;

   uint32_t qf_count = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, NULL);
   VkQueueFamilyProperties *qfs = calloc(qf_count, sizeof(*qfs));
   if (!qfs)
      return 1;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qf_count, qfs);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < qf_count; i++)
      if (qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   free(qfs);
   if (qf == UINT32_MAX) {
      fprintf(stderr, "FATAL no graphics queue\n");
      return 1;
   }

   const char *enabled[1] = {
      VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME,
   };
   float priority = 1.0f;
   VkDevice dev;
   CHECK(vkCreateDevice(pd, &(VkDeviceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &(VkDeviceQueueCreateInfo) {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
         .queueFamilyIndex = qf,
         .queueCount = 1,
         .pQueuePriorities = &priority,
      },
      .enabledExtensionCount = want_ext ? 1u : 0u,
      .ppEnabledExtensionNames = want_ext ? enabled : NULL,
   }, NULL, &dev));

   printf("sparseBinding=%d report_ext_enabled=%d\n", features.sparseBinding,
          want_ext);
   fflush(stdout);

   VkBuffer buffer;
   CHECK(vkCreateBuffer(dev, &(VkBufferCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = 1 << 20,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT,
   }, NULL, &buffer));

   printf("mark=before-buffer-bind\n");
   fflush(stdout);
   CHECK(vkBindBufferMemory2(dev, 1, &(VkBindBufferMemoryInfo) {
      .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO,
      .buffer = buffer,
      .memory = VK_NULL_HANDLE,
      .memoryOffset = 0,
   }));
   printf("mark=after-buffer-bind\n");
   fflush(stdout);

   VkImage image;
   CHECK(vkCreateImage(dev, &(VkImageCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { 256, 256, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT,
   }, NULL, &image));

   printf("mark=before-image-bind\n");
   fflush(stdout);
   CHECK(vkBindImageMemory2(dev, 1, &(VkBindImageMemoryInfo) {
      .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
      .image = image,
      .memory = VK_NULL_HANDLE,
      .memoryOffset = 0,
   }));
   printf("mark=after-image-bind\n");
   fflush(stdout);

   vkDestroyImage(dev, image, NULL);
   vkDestroyBuffer(dev, buffer, NULL);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(instance, NULL);
   printf("result=0\n");
   return 0;
}
