/*
 * A narrow vkCmdCopyImage() probe for the Turnip mutable-image path.
 *
 * The point is to exercise this classification:
 *
 *   is_swapped_format(dst_format, src_image->layout[0].is_mutable)
 *
 * with an immutable source image and a mutable destination image.  If the
 * destination mutability is read from the wrong image, the driver can choose a
 * direct blit where a staging blit is needed.
 *
 * This probe reads both images back after the copy and compares:
 *
 *   expected raw source data vs src readback
 *   expected raw source data vs dst readback
 *   src readback vs dst readback
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define W 64
#define H 32

#define CHECK(x)                                                        \
   do {                                                                 \
      VkResult r_ = (x);                                                \
      if (r_ != VK_SUCCESS) {                                          \
         fprintf(stderr, "FATAL %s:%d %s -> %d\n", __FILE__, __LINE__,  \
                 #x, (int) r_);                                        \
         exit(1);                                                       \
      }                                                                 \
   } while (0)

typedef enum {
   PROBE_PASS = 0,
   PROBE_FAIL = 1,
   PROBE_SKIP = 2,
} probe_result;

static VkInstance instance = VK_NULL_HANDLE;
static VkPhysicalDevice phys_dev = VK_NULL_HANDLE;
static VkDevice device = VK_NULL_HANDLE;
static VkQueue queue = VK_NULL_HANDLE;
static uint32_t queue_family = UINT32_MAX;

static uint32_t
find_memory_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   VkPhysicalDeviceMemoryProperties props;
   vkGetPhysicalDeviceMemoryProperties(phys_dev, &props);

   for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
      if ((bits & (1u << i)) &&
          (props.memoryTypes[i].propertyFlags & want) == want)
         return i;
   }

   for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
      if (bits & (1u << i))
         return i;
   }

   fprintf(stderr, "FATAL no memory type bits=0x%x\n", bits);
   exit(1);
}

static uint32_t
pattern_byte(uint64_t i)
{
   return (uint32_t)((i * 0x1000193u) ^ 0x5a17a17u);
}

static void
fill_pattern(void *dst, size_t n)
{
   uint8_t *p = dst;
   for (size_t i = 0; i < n; i++)
      p[i] = (uint8_t) pattern_byte(i);
}

static const char *
fmt_name(VkFormat fmt)
{
   switch (fmt) {
   case VK_FORMAT_B8G8R8A8_UNORM:
      return "B8G8R8A8_UNORM";
   case VK_FORMAT_R8G8B8A8_UNORM:
      return "R8G8B8A8_UNORM";
   case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
      return "A2R10G10B10_UNORM_PACK32";
   case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
      return "A2B10G10R10_UNORM_PACK32";
   default:
      return "VK_FORMAT_other";
   }
}

struct HostBuffer {
   VkBuffer buf;
   VkDeviceMemory mem;
   void *map;
   VkDeviceSize size;
};

static void
create_host_buffer(struct HostBuffer *hb, VkDeviceSize size, const char *label)
{
   memset(hb, 0, sizeof(*hb));
   hb->size = size;

   VkBufferCreateInfo bci = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };

   VkResult r = vkCreateBuffer(device, &bci, NULL, &hb->buf);
   if (r != VK_SUCCESS) {
      fprintf(stderr, "FATAL vkCreateBuffer(%s) -> %d\n", label, (int) r);
      exit(1);
   }

   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(device, hb->buf, &mr);

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mr.size,
      .memoryTypeIndex = find_memory_type(mr.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
   };

   CHECK(vkAllocateMemory(device, &mai, NULL, &hb->mem));
   CHECK(vkBindBufferMemory(device, hb->buf, hb->mem, 0));
   CHECK(vkMapMemory(device, hb->mem, 0, size, 0, &hb->map));
}

static void
destroy_host_buffer(struct HostBuffer *hb)
{
   if (hb->map)
      vkUnmapMemory(device, hb->mem);
   if (hb->buf)
      vkDestroyBuffer(device, hb->buf, NULL);
   if (hb->mem)
      vkFreeMemory(device, hb->mem, NULL);
   memset(hb, 0, sizeof(*hb));
}

static probe_result
create_image(VkImage *img, VkDeviceMemory *mem, VkFormat fmt,
             bool mutable_image, VkFormat other_fmt, const char *label)
{
   *img = VK_NULL_HANDLE;
   *mem = VK_NULL_HANDLE;

   VkFormat view_formats[2] = { fmt, other_fmt };
   VkImageFormatListCreateInfo list = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
      .pNext = NULL,
      .viewFormatCount = 2,
      .pViewFormats = view_formats,
   };

   VkImageCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .pNext = mutable_image ? &list : NULL,
      .flags = mutable_image ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = fmt,
      .extent = { W, H, 1 },
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT |
               VK_IMAGE_USAGE_SAMPLED_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
   };

   VkResult r = vkCreateImage(device, &ici, NULL, img);
   if (r != VK_SUCCESS) {
      printf("  SKIP cannot create image %s fmt=%s mutable=%d: %d\n",
             label, fmt_name(fmt), mutable_image, (int) r);
      return PROBE_SKIP;
   }

   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(device, *img, &mr);

   VkMemoryAllocateInfo mai = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = mr.size,
      .memoryTypeIndex = find_memory_type(mr.memoryTypeBits,
         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
   };

   r = vkAllocateMemory(device, &mai, NULL, mem);
   if (r != VK_SUCCESS) {
      printf("  SKIP cannot allocate image %s memory: %d\n", label, (int) r);
      vkDestroyImage(device, *img, NULL);
      *img = VK_NULL_HANDLE;
      return PROBE_SKIP;
   }

   CHECK(vkBindImageMemory(device, *img, *mem, 0));

   printf("  image %-8s fmt=%-24s mutable=%d memreq=0x%zx\n",
          label, fmt_name(fmt), mutable_image, (size_t) mr.size);

   return PROBE_PASS;
}

static void
destroy_image(VkImage img, VkDeviceMemory mem)
{
   if (img)
      vkDestroyImage(device, img, NULL);
   if (mem)
      vkFreeMemory(device, mem, NULL);
}

static VkImageSubresourceRange
all_subresource(void)
{
   VkImageSubresourceRange r = {
      .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
      .baseMipLevel = 0,
      .levelCount = 1,
      .baseArrayLayer = 0,
      .layerCount = 1,
   };
   return r;
}

static VkImageMemoryBarrier
image_barrier(VkImage img, VkAccessFlags src_access, VkAccessFlags dst_access,
              VkImageLayout old_layout, VkImageLayout new_layout)
{
   VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = src_access,
      .dstAccessMask = dst_access,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = img,
      .subresourceRange = all_subresource(),
   };
   return b;
}

static size_t
count_mismatches(const uint8_t *a, const uint8_t *b, size_t n, size_t *first_bad,
                 uint8_t *a_at, uint8_t *b_at)
{
   size_t mismatches = 0;
   *first_bad = (size_t) -1;
   *a_at = 0;
   *b_at = 0;

   for (size_t i = 0; i < n; i++) {
      if (a[i] != b[i]) {
         if (mismatches == 0) {
            *first_bad = i;
            *a_at = a[i];
            *b_at = b[i];
         }
         mismatches++;
      }
   }

   return mismatches;
}

static probe_result
run_case(VkFormat src_fmt, VkFormat dst_fmt,
         bool src_mutable, bool dst_mutable, const char *name)
{
   const size_t size = (size_t) W * H * 4;
   VkImage src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
   VkDeviceMemory src_mem = VK_NULL_HANDLE, dst_mem = VK_NULL_HANDLE;
   struct HostBuffer in_buf = { 0 }, dst_buf = { 0 }, src_buf = { 0 };

   printf("\n%s:\n", name);
   printf("  src=%s/%s dst=%s/%s\n", fmt_name(src_fmt),
          src_mutable ? "MUT" : "IMM", fmt_name(dst_fmt),
          dst_mutable ? "MUT" : "IMM");

   create_host_buffer(&in_buf, size, "in");
   fill_pattern(in_buf.map, size);

   if (create_image(&src, &src_mem, src_fmt, src_mutable, dst_fmt, "src") == PROBE_SKIP) {
      destroy_host_buffer(&in_buf);
      return PROBE_SKIP;
   }

   if (create_image(&dst, &dst_mem, dst_fmt, dst_mutable, src_fmt, "dst") == PROBE_SKIP) {
      destroy_image(src, src_mem);
      destroy_host_buffer(&in_buf);
      return PROBE_SKIP;
   }

   create_host_buffer(&dst_buf, size, "dst-readback");
   create_host_buffer(&src_buf, size, "src-readback");
   memset(dst_buf.map, 0xa5, size);
   memset(src_buf.map, 0x5a, size);

   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandPoolCreateInfo cpci = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = queue_family,
   };
   CHECK(vkCreateCommandPool(device, &cpci, NULL, &pool));

   VkCommandBuffer cb = VK_NULL_HANDLE;
   VkCommandBufferAllocateInfo cbai = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   CHECK(vkAllocateCommandBuffers(device, &cbai, &cb));

   VkCommandBufferBeginInfo begin = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   CHECK(vkBeginCommandBuffer(cb, &begin));

   VkImageMemoryBarrier barriers[2];

   barriers[0] = image_barrier(src, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   barriers[1] = image_barrier(dst, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        0, NULL, 0, NULL, 2, barriers);

   VkBufferImageCopy bic = {
      .bufferOffset = 0,
      .bufferRowLength = 0,
      .bufferImageHeight = 0,
      .imageSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .imageOffset = { 0, 0, 0 },
      .imageExtent = { W, H, 1 },
   };

   vkCmdCopyBufferToImage(cb, in_buf.buf, src,
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);

   barriers[0] = image_barrier(src, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   barriers[1] = image_barrier(dst, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        0, NULL, 0, NULL, 2, barriers);

   VkImageCopy region = {
      .srcSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .srcOffset = { 0, 0, 0 },
      .dstSubresource = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .mipLevel = 0,
         .baseArrayLayer = 0,
         .layerCount = 1,
      },
      .dstOffset = { 0, 0, 0 },
      .extent = { W, H, 1 },
   };

   vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

   barriers[0] = image_barrier(dst, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   barriers[1] = image_barrier(src, VK_ACCESS_TRANSFER_READ_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        0, NULL, 0, NULL, 2, barriers);

   vkCmdCopyImageToBuffer(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          dst_buf.buf, 1, &bic);
   vkCmdCopyImageToBuffer(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                          src_buf.buf, 1, &bic);

   CHECK(vkEndCommandBuffer(cb));

   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .commandBufferCount = 1,
      .pCommandBuffers = &cb,
   };
   CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   CHECK(vkQueueWaitIdle(queue));

   size_t first = (size_t) -1;
   uint8_t a_at = 0, b_at = 0;

   size_t src_mismatches =
      count_mismatches(in_buf.map, src_buf.map, size, &first, &a_at, &b_at);
   printf("  src vs expected: mismatches=%zu", src_mismatches);
   if (src_mismatches)
      printf(" first=%zu expected=0x%02x got=0x%02x", first, a_at, b_at);
   printf("\n");

   size_t dst_mismatches =
      count_mismatches(in_buf.map, dst_buf.map, size, &first, &a_at, &b_at);
   printf("  dst vs expected: mismatches=%zu", dst_mismatches);
   if (dst_mismatches)
      printf(" first=%zu expected=0x%02x got=0x%02x", first, a_at, b_at);
   printf("\n");

   size_t dst_vs_src =
      count_mismatches(src_buf.map, dst_buf.map, size, &first, &a_at, &b_at);
   printf("  dst vs src     : mismatches=%zu", dst_vs_src);
   if (dst_vs_src)
      printf(" first=%zu src=0x%02x dst=0x%02x", first, a_at, b_at);
   printf("\n");

   vkDestroyCommandPool(device, pool, NULL);
   destroy_host_buffer(&in_buf);
   destroy_host_buffer(&dst_buf);
   destroy_host_buffer(&src_buf);
   destroy_image(src, src_mem);
   destroy_image(dst, dst_mem);

   if (src_mismatches || dst_mismatches || dst_vs_src) {
      printf("  FAIL %s\n", name);
      return PROBE_FAIL;
   }

   printf("  PASS %s\n", name);
   return PROBE_PASS;
}

static void
init_device(void)
{
   VkApplicationInfo ai = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "a740-copy-mutable-probe",
      .apiVersion = VK_API_VERSION_1_3,
   };

   VkInstanceCreateInfo ici = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai,
   };

   CHECK(vkCreateInstance(&ici, NULL, &instance));

   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(instance, &n, NULL));
   VkPhysicalDevice *devs = calloc(n, sizeof(devs[0]));
   CHECK(vkEnumeratePhysicalDevices(instance, &n, devs));

   for (uint32_t i = 0; i < n; i++) {
      VkPhysicalDeviceProperties p;
      vkGetPhysicalDeviceProperties(devs[i], &p);
      if (p.vendorID == 0x5143) {
         phys_dev = devs[i];
         break;
      }
   }

   if (!phys_dev) {
      for (uint32_t i = 0; i < n; i++) {
         VkPhysicalDeviceProperties p;
         vkGetPhysicalDeviceProperties(devs[i], &p);
         if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            phys_dev = devs[i];
            break;
         }
      }
   }

   if (!phys_dev)
      phys_dev = devs[0];

   VkPhysicalDeviceProperties p;
   vkGetPhysicalDeviceProperties(phys_dev, &p);
   printf("device: %s (vendor 0x%x, chip_id 0x%x)\n",
          p.deviceName, p.vendorID, p.deviceID);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(phys_dev, &qn, NULL);
   VkQueueFamilyProperties *qs = calloc(qn, sizeof(qs[0]));
   vkGetPhysicalDeviceQueueFamilyProperties(phys_dev, &qn, qs);

   for (uint32_t i = 0; i < qn; i++) {
      if (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         queue_family = i;
         break;
      }
   }

   if (queue_family == UINT32_MAX) {
      for (uint32_t i = 0; i < qn; i++) {
         if (qs[i].queueFlags & VK_QUEUE_TRANSFER_BIT) {
            queue_family = i;
            break;
         }
      }
   }

   if (queue_family == UINT32_MAX)
      queue_family = 0;

   free(qs);

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = queue_family,
      .queueCount = 1,
      .pQueuePriorities = &prio,
   };

   VkDeviceCreateInfo dci = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &qci,
   };

   CHECK(vkCreateDevice(phys_dev, &dci, NULL, &device));
   vkGetDeviceQueue(device, queue_family, 0, &queue);
}

static void
shutdown(void)
{
   if (device) {
      vkDeviceWaitIdle(device);
      vkDestroyDevice(device, NULL);
   }
   if (instance)
      vkDestroyInstance(instance, NULL);
}

int
main(void)
{
   int fails = 0;
   int skips = 0;

   /* Keep case labels interleaved with diagnostic output from the driver. */
   setvbuf(stdout, NULL, _IONBF, 0);

   init_device();

   struct {
      VkFormat src;
      VkFormat dst;
      bool src_mutable;
      bool dst_mutable;
      const char *name;
   } cases[] = {
      { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, false, false,
        "control-bgra-immutable-to-immutable" },
      { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, false, true,
        "key-bgra-immutable-to-rgba-mutable" },
      { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, true, false,
        "reverse-bgra-mutable-to-rgba-immutable" },
      { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, true, true,
        "both-bgra-mutable-to-rgba-mutable" },
      { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, false, true,
        "key-rgba-immutable-to-bgra-mutable" },
      { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, true, false,
        "reverse-rgba-mutable-to-bgra-immutable" },
      { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, true, true,
        "both-rgba-mutable-to-bgra-mutable" },
      { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2R10G10B10_UNORM_PACK32, false, true,
        "key-a2b10-immutable-to-a2r10-mutable" },
      { VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_UNORM_PACK32, false, true,
        "key-a2r10-immutable-to-a2b10-mutable" },
   };

   for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      probe_result r = run_case(cases[i].src, cases[i].dst,
                                cases[i].src_mutable, cases[i].dst_mutable,
                                cases[i].name);
      if (r == PROBE_FAIL)
         fails++;
      else if (r == PROBE_SKIP)
         skips++;
   }

   shutdown();

   printf("\nSUMMARY: %d FAIL, %d SKIP\n", fails, skips);
   return fails ? 1 : 0;
}
