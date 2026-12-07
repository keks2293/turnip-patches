/*
 * a740-image-memreq-census - what does an image cost, and how much of that is the LRZ tail?
 *
 * The backlog listed "LRZ images are allocated eagerly at depth-image creation" as a driver-side
 * memory candidate.  Read from the code (tu_image.cc:848-878) it is true and it is also baked in:
 * fdl6_lrz_layout_init() is given image->total_size as its base and the result is ADDED to the
 * image's own allocation, so the tail has no existence apart from the image BO - "allocating it
 * later" would mean a second GEM object with its own IOVA range per depth image.  Whether that is
 * worth anything is a number, not an argument, so this census prints the size of every row twice:
 * once with the driver's LRZ support on, once with TU_DEBUG=nolrz, which takes the same branch of
 * the same `if` (device->use_lrz).  The delta is the whole prize a lazy-LRZ patch could ever get,
 * per image, on the shipping driver.
 *
 * Colour formats are in the table as controls: they must show delta = 0, which is what makes the
 * depth deltas attributable to the LRZ branch rather than to the debug flag changing something
 * else.
 *
 * Prints one line per row:
 *   MEMREQ fmt=<name> <W>x<H> layers=<L> samples=<S> size=<bytes> align=<bytes>
 * Exit 0 always: this is a census, the verdict is written from the two runs' diff.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

struct row {
   VkFormat format;
   const char *name;
   uint32_t w, h, layers, samples;
   VkImageUsageFlags usage;
};

#define DEPTH_USAGE (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)
#define COLOR_USAGE (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)

static const struct row rows[] = {
   { VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", 1600, 900, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", 1920, 1080, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", 2560, 1440, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", 512, 512, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", 1920, 1080, 2, 1, DEPTH_USAGE },
   { VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT", 1920, 1080, 1, 4, DEPTH_USAGE },
   { VK_FORMAT_D32_SFLOAT, "D32_SFLOAT", 1920, 1080, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_D32_SFLOAT_S8_UINT, "D32_SFLOAT_S8_UINT", 1920, 1080, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_X8_D24_UNORM_PACK32, "X8_D24_UNORM_PACK32", 1920, 1080, 1, 1, DEPTH_USAGE },
   { VK_FORMAT_D16_UNORM, "D16_UNORM", 1920, 1080, 1, 1, DEPTH_USAGE },
   /* controls: no depth aspect, so no LRZ tail either way */
   { VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", 1920, 1080, 1, 1, COLOR_USAGE },
   { VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", 1920, 1080, 1, 4, COLOR_USAGE },
   { VK_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT", 1920, 1080, 1, 1, COLOR_USAGE },
};

#define VK_CHECK(x)                                                                              \
   do {                                                                                          \
      VkResult _r = (x);                                                                         \
      if (_r != VK_SUCCESS) {                                                                    \
         printf("FAIL %s -> %d\n", #x, (int) _r);                                                 \
         return 77;                                                                              \
      }                                                                                          \
   } while (0)

int
main(void)
{
   const VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                   .pApplicationName = "image-memreq",
                                   .apiVersion = VK_API_VERSION_1_1 };
   const VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                      .pApplicationInfo = &app };
   VkInstance instance;
   VK_CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t n = 0;
   VK_CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   if (n == 0) {
      printf("no device\n");
      return 77;
   }
   VkPhysicalDevice *devs = calloc(n, sizeof(*devs));
   VK_CHECK(vkEnumeratePhysicalDevices(instance, &n, devs));

   VkPhysicalDevice physical = devs[0];
   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(devs[i], &p);
      if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
         physical = devs[i];
         break;
      }
   }

   float prio = 1.0f;
   const VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                         .queueFamilyIndex = 0,
                                         .queueCount = 1,
                                         .pQueuePriorities = &prio };
   const VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                    .queueCreateInfoCount = 1,
                                    .pQueueCreateInfos = &qci };
   VkDevice device;
   if (vkCreateDevice(physical, &dci, NULL, &device) != VK_SUCCESS) {
      printf("no device queue\n");
      return 77;
   }

   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(physical, &props);
   printf("# census: image memory requirements on %s\n", props.deviceName);

   for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      const struct row *r = &rows[i];
      const VkImageCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = r->format,
         .extent = { .width = r->w, .height = r->h, .depth = 1 },
         .mipLevels = 1,
         .arrayLayers = r->layers,
         .samples = (VkSampleCountFlagBits) r->samples,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = r->usage,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      };
      VkImage image;
      if (vkCreateImage(device, &info, NULL, &image) != VK_SUCCESS) {
         printf("MEMREQ fmt=%-22s %ux%u layers=%u samples=%u size=UNSUPPORTED\n", r->name, r->w,
                r->h, r->layers, r->samples);
         continue;
      }
      VkMemoryRequirements req;
      vkGetImageMemoryRequirements(device, image, &req);
      printf("MEMREQ fmt=%-22s %ux%u layers=%u samples=%u size=%llu align=%llu\n", r->name, r->w,
             r->h, r->layers, r->samples, (unsigned long long) req.size,
             (unsigned long long) req.alignment);
      vkDestroyImage(device, image, NULL);

      /* and the dedicated-allocation cost of one small image, to show the granularity floor */
      const VkImageCreateInfo tiny = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
         .imageType = VK_IMAGE_TYPE_2D,
         .format = r->format,
         .extent = { .width = 16, .height = 16, .depth = 1 },
         .mipLevels = 1,
         .arrayLayers = 1,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = r->usage,
         .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
         .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
      };
      if (vkCreateImage(device, &tiny, NULL, &image) == VK_SUCCESS) {
         vkGetImageMemoryRequirements(device, image, &req);
         printf("MEMREQ fmt=%-22s 16x16 layers=1 samples=1 size=%llu align=%llu\n", r->name,
                (unsigned long long) req.size, (unsigned long long) req.alignment);
         vkDestroyImage(device, image, NULL);
      }
   }

   vkDestroyDevice(device, NULL);
   free(devs);
   vkDestroyInstance(instance, NULL);
   return 0;
}
