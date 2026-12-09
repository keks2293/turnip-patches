/*
 * What an image costs the CPU before a byte of it is used.
 *
 * Four calls a D3D12-style client makes per resource, timed one at a time on
 * this thread's CPU clock (CLOCK_THREAD_CPUTIME_ID, so a jiffy floor does not
 * hide a short call like it does in getrusage):
 *
 *   create       vkCreateImage + vkDestroyImage
 *   memreq       vkGetImageMemoryRequirements2 on an image that exists
 *   devmemreq    vkGetDeviceImageMemoryRequirements (VK_KHR_maintenance4) -
 *                this one has no image, so the driver builds a throwaway
 *   sublayout    vkGetImageSubresourceLayout for every mip
 *
 * The three shapes are a plain colour target, a mipmapped 3D texture and a
 * depth target with the usual mip chain, because the per-shape split is what
 * says which part of the driver the cost sits in.
 *
 * Env: IAC_ITER (2000), IAC_ROUNDS (5).
 */

#define _GNU_SOURCE
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

static uint64_t
cpu_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
   return (uint64_t) ts.tv_sec * 1000000000ull + (uint64_t) ts.tv_nsec;
}

static uint32_t
env_u32(const char *name, uint32_t fallback)
{
   const char *v = getenv(name);
   if (!v || !*v)
      return fallback;
   char *end = NULL;
   unsigned long n = strtoul(v, &end, 10);
   if (end == v || *end || n == 0 || n > 10000000)
      return fallback;
   return (uint32_t) n;
}

struct shape {
   const char *name;
   VkImageCreateInfo ci;
};

static void
print_case(const char *shape, const char *call, uint32_t iter, uint64_t ns)
{
   printf("%-8s %-10s iter=%u total_ns=%" PRIu64 " ns_per_call=%" PRIu64 "\n",
          shape, call, iter, ns, ns / iter);
}

int
main(void)
{
   uint32_t iter = env_u32("IAC_ITER", 2000);
   uint32_t rounds = env_u32("IAC_ROUNDS", 5);

   VkApplicationInfo app = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-image-alloc-cpu-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };
   VkInstance instance;
   CHECK(vkCreateInstance(&(VkInstanceCreateInfo) {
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
   }, NULL, &dev));

   PFN_vkGetDeviceImageMemoryRequirements p_devmemreq =
      (PFN_vkGetDeviceImageMemoryRequirements) vkGetDeviceProcAddr(
         dev, "vkGetDeviceImageMemoryRequirements");
   if (!p_devmemreq) {
      fprintf(stderr, "FATAL no vkGetDeviceImageMemoryRequirements\n");
      return 1;
   }

   struct shape shapes[3];
   memset(shapes, 0, sizeof(shapes));

   shapes[0].name = "color";
   shapes[0].ci = (VkImageCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = { 1024, 1024, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT |
               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };

   shapes[1].name = "mipmap";
   shapes[1].ci = shapes[0].ci;
   shapes[1].ci.imageType = VK_IMAGE_TYPE_3D;
   shapes[1].ci.extent = (VkExtent3D) { 512, 512, 32 };
   shapes[1].ci.mipLevels = 6;
   shapes[1].ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT;

   shapes[2].name = "depth";
   shapes[2].ci = shapes[0].ci;
   shapes[2].ci.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
   shapes[2].ci.extent = (VkExtent3D) { 2048, 2048, 1 };
   shapes[2].ci.mipLevels = 12;
   shapes[2].ci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT;

   for (int s = 0; s < 3; s++) {
      VkImage image;
      CHECK(vkCreateImage(dev, &shapes[s].ci, NULL, &image));

      VkMemoryRequirements2 req = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
      };
      VkImageMemoryRequirementsInfo2 info = {
         .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2,
         .image = image,
      };
      vkGetImageMemoryRequirements2(dev, &info, &req);

      VkDeviceImageMemoryRequirements dimr = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS,
         .pCreateInfo = &shapes[s].ci,
         .planeAspect = VK_IMAGE_ASPECT_NONE,
      };
      VkMemoryRequirements2 dreq = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
      };
      p_devmemreq(dev, &dimr, &dreq);

      printf("%-8s size=%" PRIu64 " align=%" PRIu64 " memtype_bits=0x%x"
             " | devmemreq size=%" PRIu64 "\n",
             shapes[s].name, req.memoryRequirements.size,
             req.memoryRequirements.alignment, req.memoryRequirements.memoryTypeBits,
             dreq.memoryRequirements.size);

      int mips = (int) shapes[s].ci.mipLevels;

      for (uint32_t r = 0; r < rounds; r++) {
         uint64_t t0 = cpu_ns();
         for (uint32_t i = 0; i < iter; i++) {
            VkImage tmp;
            CHECK(vkCreateImage(dev, &shapes[s].ci, NULL, &tmp));
            vkDestroyImage(dev, tmp, NULL);
         }
         print_case(shapes[s].name, "create", iter, cpu_ns() - t0);

         t0 = cpu_ns();
         for (uint32_t i = 0; i < iter; i++)
            vkGetImageMemoryRequirements2(dev, &info, &req);
         print_case(shapes[s].name, "memreq", iter, cpu_ns() - t0);

         t0 = cpu_ns();
         for (uint32_t i = 0; i < iter; i++)
            p_devmemreq(dev, &dimr, &dreq);
         print_case(shapes[s].name, "devmemreq", iter, cpu_ns() - t0);

         t0 = cpu_ns();
         for (uint32_t i = 0; i < iter; i++) {
            VkImageSubresource sub = {
               .aspectMask = shapes[s].ci.format == VK_FORMAT_D32_SFLOAT_S8_UINT ?
                  VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
               .mipLevel = i % (uint32_t) mips,
               .arrayLayer = 0,
            };
            VkSubresourceLayout layout;
            vkGetImageSubresourceLayout(dev, image, &sub, &layout);
         }
         print_case(shapes[s].name, "sublayout", iter, cpu_ns() - t0);
      }

      vkDestroyImage(dev, image, NULL);
   }

   printf("device=%s api=%u.%u\n", props.deviceName,
          VK_API_VERSION_MAJOR(props.apiVersion),
          VK_API_VERSION_MINOR(props.apiVersion));
   return 0;
}
