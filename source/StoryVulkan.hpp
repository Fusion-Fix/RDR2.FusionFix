#pragma once
#ifdef ASI_OVERLAY
namespace StoryDebug::vk
{
    thread_local bool drawing{};
    SafetyHookInline instanceProc, deviceProc, createDeviceExport;
    struct DeviceInfo
    {
        VkPhysicalDevice gpu{};
        std::vector<uint32_t> families;
    };
    std::unordered_map<VkDevice, DeviceInfo> devices;
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue graphics{};
    uint32_t family{};
    VkSurfaceKHR surface{};
    HWND window{};
    VkSwapchainKHR chain{};
    VkExtent2D extent{};
    VkFormat format{};
    VkImageUsageFlags usage{};
    std::vector<VkImage> images;

    PFN_vkVoidFunction load(const char* name, void*)
    {
        if (device)
            if (auto proc = deviceProc.unsafe_call<PFN_vkVoidFunction>(device, name)) return proc;
        return instanceProc.unsafe_call<PFN_vkVoidFunction>(instance, name);
    }

    // The loader and the driver's device dispatch may have different entry points.
    // Always forward through the one returned by the previous resolver.
    template<int Path> struct Dispatch
    {
        static inline std::atomic<PFN_vkCreateWin32SurfaceKHR> surfaceNext{};
        static inline std::atomic<PFN_vkCreateDevice> deviceNext{};
        static inline std::atomic<PFN_vkCreateSwapchainKHR> chainNext{};
        static inline std::atomic<PFN_vkQueuePresentKHR> presentNext{};
        static inline std::atomic<PFN_vkDestroySwapchainKHR> freeChainNext{};
        static inline std::atomic<PFN_vkDestroyDevice> freeDeviceNext{};

        static VkResult VKAPI_CALL createSurface(VkInstance inst, const VkWin32SurfaceCreateInfoKHR* info,
            const VkAllocationCallbacks* alloc, VkSurfaceKHR* out)
        {
            auto result = surfaceNext.load()(inst, info, alloc, out);
            if (result == VK_SUCCESS)
            {
                std::lock_guard lock(renderMutex);
                instance = inst;
                surface = *out;
                window = info->hwnd;
            }
            return result;
        }

        static VkResult VKAPI_CALL createDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
            const VkAllocationCallbacks* alloc, VkDevice* out)
        {
            VkResult result;
            if constexpr (Path == 2)
                result = createDeviceExport.unsafe_call<VkResult>(gpu, info, alloc, out);
            else
                result = deviceNext.load()(gpu, info, alloc, out);
            if (result != VK_SUCCESS) return result;
            std::lock_guard lock(renderMutex);
            auto& record = devices[*out];
            record = { gpu };
            for (uint32_t i = 0; i < info->queueCreateInfoCount; ++i)
            {
                auto& q = info->pQueueCreateInfos[i];
                if (!q.flags && q.queueCount) record.families.push_back(q.queueFamilyIndex);
            }
            return result;
        }

        // A device can be created before the window surface identifies its instance.
        static bool selectDevice(VkDevice dev)
        {
            if (device) return device == dev;
            auto it = devices.find(dev);
            if (!instance || it == devices.end()) return false;
            auto gpu = it->second.gpu;
            auto props = PFN_vkGetPhysicalDeviceQueueFamilyProperties(load("vkGetPhysicalDeviceQueueFamilyProperties", nullptr));
            auto get = deviceProc.unsafe_call<PFN_vkGetDeviceQueue>(dev, "vkGetDeviceQueue");
            if (!props || !get) return false;
            uint32_t count{};
            props(gpu, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            props(gpu, &count, families.data());
            for (auto index : it->second.families)
            {
                if (index >= count || !(families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                get(dev, index, 0, &graphics);
                if (!graphics) continue;
                physical = gpu;
                device = dev;
                family = index;
                return true;
            }
            return false;
        }

        static VkResult VKAPI_CALL createChain(VkDevice dev, const VkSwapchainCreateInfoKHR* info,
            const VkAllocationCallbacks* alloc, VkSwapchainKHR* out)
        {
            auto result = chainNext.load()(dev, info, alloc, out);
            if (result != VK_SUCCESS) return result;
            std::lock_guard lock(renderMutex);
            if (surface != info->surface || !selectDevice(dev) || !(info->imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
                info->imageArrayLayers != 1 || (info->flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR)) return result;
            auto get = PFN_vkGetSwapchainImagesKHR(load("vkGetSwapchainImagesKHR", nullptr));
            uint32_t count{};
            if (!get || get(dev, *out, &count, nullptr) || !count) return result;
            std::vector<VkImage> next(count);
            if (get(dev, *out, &count, next.data())) return result;
            vulkan.BeforeReset();
            chain = *out;
            extent = info->imageExtent;
            format = info->imageFormat;
            usage = info->imageUsage;
            images = std::move(next);
            Bind(window, &vulkan);
            return result;
        }

        static void VKAPI_CALL freeChain(VkDevice dev, VkSwapchainKHR old, const VkAllocationCallbacks* alloc)
        {
            {
                std::lock_guard lock(renderMutex);
                if (old && old == chain && dev == device)
                {
                    vulkan.BeforeReset();
                    chain = nullptr;
                    images.clear();
                }
            }
            freeChainNext.load()(dev, old, alloc);
        }

        static void VKAPI_CALL freeDevice(VkDevice dev, const VkAllocationCallbacks* alloc)
        {
            {
                std::lock_guard lock(renderMutex);
                devices.erase(dev);
                if (dev && dev == device)
                {
                    vulkan.ShutdownRenderer();
                    chain = nullptr;
                    graphics = nullptr;
                    device = nullptr;
                    images.clear();
                }
            }
            freeDeviceNext.load()(dev, alloc);
        }

        static VkResult VKAPI_CALL presentImage(VkQueue queue, const VkPresentInfoKHR* info)
        {
            if (drawing || info->swapchainCount != 1) return presentNext.load()(queue, info);
            VkPresentInfoKHR local = *info;
            VkSemaphore done{};
            drawing = true;
            {
                std::unique_lock lock(renderMutex, std::try_to_lock);
                if (lock && chain && chain == info->pSwapchains[0] && queue == graphics && IsWindowVisible(window))
                {
                    if (current == &vulkan && LiveFrame())
                    {
                        asi_overlay::VulkanOverlay::Target target{ instance, physical, device, graphics, family,
                            chain, format, extent, images, load, nullptr, usage };
                        done = vulkan.Present(window, host, target, info->pImageIndices[0],
                            { info->pWaitSemaphores, info->waitSemaphoreCount }, queue);
                    }
                }
            }
            if (done)
            {
                local.waitSemaphoreCount = 1;
                local.pWaitSemaphores = &done;
            }
            auto result = presentNext.load()(queue, &local);
            drawing = false;
            return result;
        }

        static PFN_vkVoidFunction resolve(const char* name, PFN_vkVoidFunction proc)
        {
            if (!proc) return nullptr;
#define STORY_VK_BIND(symbol, next, hook) \
            if (!strcmp(name, #symbol)) \
            { \
                if (proc == reinterpret_cast<PFN_vkVoidFunction>(hook)) return proc; \
                next = reinterpret_cast<PFN_##symbol>(proc); \
                return reinterpret_cast<PFN_vkVoidFunction>(hook); \
            }
            STORY_VK_BIND(vkCreateWin32SurfaceKHR, surfaceNext, createSurface)
            STORY_VK_BIND(vkCreateDevice, deviceNext, createDevice)
            STORY_VK_BIND(vkCreateSwapchainKHR, chainNext, createChain)
            STORY_VK_BIND(vkQueuePresentKHR, presentNext, presentImage)
            STORY_VK_BIND(vkDestroySwapchainKHR, freeChainNext, freeChain)
            STORY_VK_BIND(vkDestroyDevice, freeDeviceNext, freeDevice)
#undef STORY_VK_BIND
            return proc;
        }
    };

    PFN_vkVoidFunction VKAPI_CALL getDevice(VkDevice dev, const char* name)
    {
        return Dispatch<1>::resolve(name, deviceProc.unsafe_call<PFN_vkVoidFunction>(dev, name));
    }

    PFN_vkVoidFunction VKAPI_CALL getInstance(VkInstance inst, const char* name)
    {
        auto proc = instanceProc.unsafe_call<PFN_vkVoidFunction>(inst, name);
        if (!proc) return nullptr;
        if (!strcmp(name, "vkGetDeviceProcAddr")) return PFN_vkVoidFunction(getDevice);
        if (inst && !strcmp(name, "vkCreateDevice"))
        {
            std::lock_guard lock(renderMutex);
            if (!device) instance = inst;
        }
        return Dispatch<0>::resolve(name, proc);
    }

    void install()
    {
        // Keep the loader resident across renderer changes and capability probes.
        auto library = LoadLibraryW(L"vulkan-1.dll");
        if (!library) return;
        deviceProc = safetyhook::create_inline(GetProcAddress(library, "vkGetDeviceProcAddr"), getDevice);
        if (deviceProc) instanceProc = safetyhook::create_inline(GetProcAddress(library, "vkGetInstanceProcAddr"), getInstance);
        if (!instanceProc) deviceProc.reset();
        else createDeviceExport = safetyhook::create_inline(GetProcAddress(library, "vkCreateDevice"), Dispatch<2>::createDevice);
    }
}
#endif
