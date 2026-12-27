/* Robustness, informational: what does turnip do when a secondary command
 * buffer is begun with pInheritanceInfo = NULL?
 *
 * CORRECTION (2026-12-27): an earlier revision of this header called the call
 * legal and quoted a "MUST behave as if zeroed" spec sentence.  That sentence
 * does not exist in the Specification (checked the VkCommandBufferBeginInfo,
 * vkBeginCommandBuffer and VkCommandBufferInheritanceInfo pages, Vulkan 1.0
 * and latest).  The call is INVALID USAGE:
 * VUID-vkBeginCommandBuffer-commandBuffer-00051 (present since Vulkan 1.0):
 *   "If commandBuffer is a secondary command buffer, the pInheritanceInfo
 *    member of pBeginInfo must be a valid VkCommandBufferInheritanceInfo
 *    structure."
 * Per the repo rules this probe measures an invalid shape for information
 * only; its result must never gate anything and is not a conformance verdict.
 *
 * tu_BeginCommandBuffer reads pInheritanceInfo->pipelineStatistics and
 * ->occlusionQueryEnable for every secondary, behind only
 * assert(pBeginInfo->pInheritanceInfo), which NDEBUG compiles out, so a
 * release build takes SIGSEGV on this invalid input.  RADV, ANV and nvk
 * dereference unconditionally as well; v3dv only reads the pointer under
 * RENDER_PASS_CONTINUE.  This probe calls it with NULL on a device, with a
 * SIGSEGV handler that names the faulting module and symbol (dladdr) so the
 * crash is attributed instead of asserted.
 *
 * rc 0  the call returned (and the probe then finished the secondary)
 * rc 1  the call returned VK_ERROR_* (a driver that rejects NULL, not a crash)
 * rc 139 the process faulted; the handler's line says where.
 */
#define _GNU_SOURCE
#include <vulkan/vulkan.h>
#include <signal.h>
#include <stdio.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
on_segv(int sig, siginfo_t *si, void *uc)
{
   ucontext_t *ctx = uc;
#if defined(__aarch64__)
   void *pc = (void *) ctx->uc_mcontext.pc;
#elif defined(__x86_64__)
   void *pc = (void *) ctx->uc_mcontext.gregs[REG_RIP];
#else
   void *pc = NULL;
#endif
   Dl_info di;
   if (pc && dladdr(pc, &di) && di.dli_fname)
      fprintf(stderr,
              "SEGV si_addr=%p pc=%p module=%s module_base=%p pc_offset=%#lx "
              "symbol=%s+%#lx\n",
              si->si_addr, pc, di.dli_fname, di.dli_fbase,
              di.dli_fbase ? (unsigned long) ((char *) pc - (char *) di.dli_fbase) : 0UL,
              di.dli_sname ? di.dli_sname : "?",
              di.dli_sname ? (unsigned long) ((char *) pc - (char *) di.dli_saddr) : 0UL);
   else
      fprintf(stderr, "SEGV si_addr=%p pc=%p (unresolved)\n", si->si_addr, pc);
   _exit(139);
}

#define VKP(x)                                                                   \
   do {                                                                         \
      if (!x) {                                                                 \
         fprintf(stderr, "missing entry point " #x "\n");                       \
         return 2;                                                              \
      }                                                                         \
   } while (0)

static VKAPI_ATTR VkResult VKAPI_CALL
ck_create_instance(VkInstance *out)
{
   return vkCreateInstance(&(VkInstanceCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
   }, NULL, out);
}

int
main(void)
{
   struct sigaction sa = {
      .sa_sigaction = on_segv,
      .sa_flags = SA_SIGINFO,
   };
   sigaction(SIGSEGV, &sa, NULL);
   sigaction(SIGBUS, &sa, NULL);

   VkInstance inst;
   if (ck_create_instance(&inst) != VK_SUCCESS)
      return 2;

   uint32_t n = 1;
   VkPhysicalDevice pd;
   if (vkEnumeratePhysicalDevices(inst, &n, &pd) != VK_SUCCESS || !n)
      return 2;

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, NULL);
   VkQueueFamilyProperties *qp = calloc(qn, sizeof *qp);
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qp);
   uint32_t qf = UINT32_MAX;
   for (uint32_t i = 0; i < qn; i++)
      if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
         qf = i;
         break;
      }
   free(qp);
   if (qf == UINT32_MAX)
      return 2;

   float prio = 1.0f;
   VkDevice dev;
   if (vkCreateDevice(pd, &(VkDeviceCreateInfo) {
          .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
          .queueCreateInfoCount = 1,
          .pQueueCreateInfos = &(VkDeviceQueueCreateInfo) {
             .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
             .queueFamilyIndex = qf,
             .queueCount = 1,
             .pQueuePriorities = &prio,
          },
       }, NULL, &dev) != VK_SUCCESS)
      return 2;

   VkCommandPool pool;
   vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .queueFamilyIndex = qf,
   }, NULL, &pool);

   VkCommandBuffer sec;
   vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .commandPool = pool,
      .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY,
      .commandBufferCount = 1,
   }, &sec);

   fprintf(stderr, "calling vkBeginCommandBuffer(secondary, flags=0, "
                   "pInheritanceInfo=NULL)\n");
   VkResult r = vkBeginCommandBuffer(sec, &(VkCommandBufferBeginInfo) {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = 0,
      .pInheritanceInfo = NULL,
   });
   if (r != VK_SUCCESS) {
      fprintf(stderr, "returned VkResult=%d\n", (int) r);
      return 1;
   }
   fprintf(stderr, "returned VK_SUCCESS\n");
   vkEndCommandBuffer(sec);
   vkDestroyDevice(dev, NULL);
   vkDestroyInstance(inst, NULL);
   return 0;
}
