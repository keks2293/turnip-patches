#include <stdio.h>
#include <vulkan/vulkan.h>
int main(void) {
   VkInstance i = {0};
   VkApplicationInfo ai = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .apiVersion = VK_MAKE_VERSION(1, 4, 0) };
   VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &ai };
   if (vkCreateInstance(&ici, 0, &i)) return 1;
   uint32_t n = 0; vkEnumeratePhysicalDevices(i, &n, 0);
   VkPhysicalDevice pd[8]; vkEnumeratePhysicalDevices(i, &n, pd);
   for (uint32_t k = 0; k < n; k++) {
      VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd[k], &p);
      printf("%s: apiVersion %u.%u.%u driverVersion %u.%u.%u\n",
             p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion),
             VK_VERSION_PATCH(p.apiVersion), 
             VK_VERSION_MAJOR(p.driverVersion), VK_VERSION_MINOR(p.driverVersion),
             VK_VERSION_PATCH(p.driverVersion));
   }
   vkDestroyInstance(i, 0);
   return 0;
}
