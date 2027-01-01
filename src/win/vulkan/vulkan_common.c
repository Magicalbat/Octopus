
b32 _vk_init_instance(void);
b32 _vk_pick_physical_device(void);
b32 _vk_create_device(void);

// Preferred layers
const char* _vk_layers[] = {
#ifndef NDEBUG
    "VK_LAYER_KHRONOS_validation",
#endif
};

// Required instance extension
const char* _vk_extensions[] = {
    "VK_KHR_surface",

#if defined(PLATFORM_WIN32)
    "VK_KHR_win32_surface",
#endif
};

// Required device extensions
const char* _vk_device_extensions[] = {
    "VK_KHR_swapchain",
};

void win_gfx_backend_init(void) {
    if (vk_state.initialized) { return; }

    if (!_vk_init_instance()) { goto error; }
    if (!_vk_pick_physical_device()) { goto error; }
    if (!_vk_create_device()) { goto error; }

    vk_state.initialized = true;
    return;

error:
    win_gfx_backend_terminate();
}

void win_gfx_backend_terminate(void) {
    if (vk_state.device) { vkDestroyDevice(vk_state.device, NULL); }
    if (vk_state.instance) { vkDestroyInstance(vk_state.instance, NULL); }

    vk_state = (win_vk_global_state){ 0 };
}

b32 _vk_init_instance(void) {
    // Finding the desired layers
    u32 enabled_layer_count = 0;
    const char* enabled_layers[ARRAY_LEN(_vk_layers)] = { 0 };
    {
        mem_arena_temp scratch = arena_scratch_get(NULL, 0);

        u32 layer_count = 0;
        vkEnumerateInstanceLayerProperties(&layer_count, 0);

        VkLayerProperties* layer_props = PUSH_ARRAY(
            scratch.arena, VkLayerProperties, layer_count
        );
        vkEnumerateInstanceLayerProperties(&layer_count, layer_props);

        for (u32 i = 0; i < ARRAY_LEN(_vk_layers); i++) {
            b32 layer_found = false;

            for (u32 j = 0; j < layer_count; j++) {
                if (strcmp(_vk_layers[i], layer_props[j].layerName) == 0) {
                    layer_found = true;
                    break;
                }
            }

            if (layer_found) {
                enabled_layers[enabled_layer_count++] = _vk_layers[i];
            } else {
                warn_emitf("Unable to find Vulkan layer '%s'", _vk_layers[i]);
            }
        }

        arena_scratch_release(scratch);
    }

    // Checking extensions
    {
        mem_arena_temp scratch = arena_scratch_get(NULL, 0);

        u32 extension_count = 0;
        vkEnumerateInstanceExtensionProperties(NULL, &extension_count, NULL);

        VkExtensionProperties* extension_props = PUSH_ARRAY(
            scratch.arena, VkExtensionProperties, extension_count
        );
        vkEnumerateInstanceExtensionProperties(
            NULL, &extension_count, extension_props
        );

        for (u32 i = 0; i < ARRAY_LEN(_vk_extensions); i++) {
            b32 layer_found = false;

            for (u32 j = 0; j < extension_count; j++) {
                if (strcmp(
                    _vk_extensions[i], extension_props[j].extensionName
                ) == 0) {
                    layer_found = true;
                    break;
                }
            }

            if (!layer_found) {
                error_emitf(
                    "Unable to find required Vulkan extension '%s'",
                    _vk_extensions[i]
                );

                return false;
            }
        } 

        arena_scratch_release(scratch);
    }

    // Creating instance
    VkInstanceCreateInfo instance_create_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,

        .pApplicationInfo = &(VkApplicationInfo){
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
            .pApplicationName = "Vulkan Learning",
            .applicationVersion = VK_MAKE_VERSION(0, 0, 1),
            .pEngineName = "No Engine",
            .engineVersion = 0,
            .apiVersion = VK_API_VERSION_1_3,
        },

        .enabledLayerCount = enabled_layer_count,
        .ppEnabledLayerNames = enabled_layers,

        .enabledExtensionCount = ARRAY_LEN(_vk_extensions),
        .ppEnabledExtensionNames = _vk_extensions,
    };

    VkResult res = vkCreateInstance(
        &instance_create_info, NULL, &vk_state.instance
    );

    if (res != VK_SUCCESS) {
        error_emit("Unable to create Vulkan instance");
        return false;
    }

    return true;
}

b32 _vk_can_queue_present(VkPhysicalDevice physical_device, u32 queue_family) {
#if defined(PLATFORM_WIN32)
    return (b32)vkGetPhysicalDeviceWin32PresentationSupportKHR(
        physical_device, queue_family
    );
#endif

// Note(Ian) I think that the wayland and x11 versions of this function 
// require a reference to the display or something, so this may need to be
// reworked in the future
}

b32 _vk_physical_device_suitable(VkPhysicalDevice physical_device) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical_device, &props);

    if (props.apiVersion < VK_API_VERSION_1_3) {
        return false;
    }

    // Checking for queue support
    {
        mem_arena_temp scratch = arena_scratch_get(NULL, 0);

        u32 queue_family_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(
            physical_device, &queue_family_count, NULL
        );

        VkQueueFamilyProperties* queue_family_props = PUSH_ARRAY(
            scratch.arena, VkQueueFamilyProperties, queue_family_count
        );
        vkGetPhysicalDeviceQueueFamilyProperties(
            physical_device, &queue_family_count, queue_family_props
        );

        b32 suitable = false;
        for (u32 i = 0; i < queue_family_count; i++) {
            if ((queue_family_props[i].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
                (queue_family_props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                _vk_can_queue_present(physical_device, i)
            ) {
                suitable = true;
                break;
            }
        }

        arena_scratch_release(scratch);

        if (!suitable) {
            return false;
        }
    }

    // Checking for extension support
    {
        mem_arena_temp scratch = arena_scratch_get(NULL, 0);

        u32 extension_props_count = 0;
        vkEnumerateDeviceExtensionProperties(
            physical_device, NULL, &extension_props_count, NULL
        );

        VkExtensionProperties* extension_props = PUSH_ARRAY(
            scratch.arena, VkExtensionProperties, extension_props_count
        );
        vkEnumerateDeviceExtensionProperties(
            physical_device, NULL, &extension_props_count, extension_props
        );

        b8 has_all_extensions = true;
        for (u32 i = 0; i < ARRAY_LEN(_vk_device_extensions); i++) {
            b8 extension_found = false;

            for (u32 j = 0; j < extension_props_count; j++) {
                if (strcmp(
                    _vk_device_extensions[i], extension_props[j].extensionName
                ) == 0) {
                    extension_found = true;
                    break;
                }
            }

            if (!extension_found) {
                has_all_extensions = false;
                break;
            }
        }

        arena_scratch_release(scratch);

        if (!has_all_extensions) {
            return false;
        }
    }

    // Note(Ian) Should we be checking feature support or does the 1.3+ check
    // cover everything needed?

    return true;
}

b32 _vk_pick_physical_device(void) {
    mem_arena_temp scratch = arena_scratch_get(NULL, 0);

    u32 physical_device_count = 0;
    vkEnumeratePhysicalDevices(vk_state.instance, &physical_device_count, NULL);

    VkPhysicalDevice* physical_devices = PUSH_ARRAY(
        scratch.arena, VkPhysicalDevice, physical_device_count
    );
    vkEnumeratePhysicalDevices(
        vk_state.instance, &physical_device_count, physical_devices
    );

    u32 best_device_score = 0;
    VkPhysicalDevice best_physical_device = NULL;

    for (u32 i = 0; i < physical_device_count; i++) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(physical_devices[i], &props);

        if (!_vk_physical_device_suitable(physical_devices[i])) {
            continue; 
        }

        u32 score = 0;
        switch (props.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: {
                score += 1000;
            } break;

            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: {
                score += 2000;
            } break;

            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: {
                score += 3000;
            } break;

            case VK_PHYSICAL_DEVICE_TYPE_OTHER:
            case VK_PHYSICAL_DEVICE_TYPE_CPU:
            case VK_PHYSICAL_DEVICE_TYPE_MAX_ENUM: {
                score += 0;
            } break;
        }

        if (score > best_device_score) {
            best_device_score = score;
            best_physical_device = physical_devices[i];
        }
    }

    arena_scratch_release(scratch);

    if (best_physical_device == NULL) {
        error_emit("Failed to find suitable physical device for Vulkan");
        return false;
    }

    vk_state.physical_device = best_physical_device;

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(vk_state.physical_device, &props);
    info_emitf("Using device '%s' for Vulkan", props.deviceName);

    return true;
}

b32 _vk_create_device(void) {
    mem_arena_temp scratch = arena_scratch_get(NULL, 0);

    u32 queue_family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(
        vk_state.physical_device, &queue_family_count, NULL
    );

    VkQueueFamilyProperties* family_props = PUSH_ARRAY(
        scratch.arena, VkQueueFamilyProperties, queue_family_count
    );
    vkGetPhysicalDeviceQueueFamilyProperties(
        vk_state.physical_device, &queue_family_count, family_props
    );

    u32 queue_family = UINT32_MAX;

    // Finding general queue family
    for (u32 i = 0; i < queue_family_count; i++) {
        if (
            (family_props[i].queueFlags & VK_QUEUE_COMPUTE_BIT) &&
            (family_props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            _vk_can_queue_present(vk_state.physical_device, i)
        ) {
            queue_family = i;
            break;
        }
    }

    if (queue_family == UINT32_MAX) {
        // Note(Ian) This technically should not be possible because this was
        // checked during the physical device selection, but I figure that it 
        // could not hurt
        error_emit("Unable to find general queue family for Vulkan");
        goto error;
    }

    f32 queue_priority = 1.0;
    VkDeviceCreateInfo device_create_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &(VkPhysicalDeviceVulkan13Features){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
            .dynamicRendering = true
        },
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &(VkDeviceQueueCreateInfo){
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = queue_family,
            .queueCount = 1,
            .pQueuePriorities = &queue_priority,
        },
        .enabledExtensionCount = ARRAY_LEN(_vk_device_extensions),
        .ppEnabledExtensionNames = _vk_device_extensions,
    };

    VkResult res = vkCreateDevice(
        vk_state.physical_device, &device_create_info,
        NULL, &vk_state.device
    );

    if (res != VK_SUCCESS) {
        error_emit("Failed to create Vulkan device");
        goto error;
    }

    vk_state.queue_family = queue_family;
    vkGetDeviceQueue(vk_state.device, queue_family, 0, &vk_state.queue);

    arena_scratch_release(scratch);

    return true;

error:
    arena_scratch_release(scratch);
    return false;
}

VkSurfaceFormatKHR _vk_choose_format(VkSurfaceKHR surface);
VkPresentModeKHR _vk_choose_present_mode(VkSurfaceKHR surface);

b32 _win_vk_equip_gfx(
    mem_arena* arena, window* win, win_vk_local_state* win_vk
) {
    win_vk->surface_format = _vk_choose_format(win_vk->surface);
    VkPresentModeKHR present_mode = _vk_choose_present_mode(win_vk->surface);

    VkSurfaceCapabilitiesKHR capabilities = { 0 };
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
        vk_state.physical_device, win_vk->surface, &capabilities
    );

    u32 surface_width = CLAMP(
        win->width,
        capabilities.minImageExtent.width,
        capabilities.maxImageExtent.width
    );

    u32 surface_height = CLAMP(
        win->height,
        capabilities.minImageExtent.height,
        capabilities.maxImageExtent.height
    );

    u32 min_image_count = MAX(3, capabilities.minImageCount);
    if (
        capabilities.maxImageCount > 0 &&
        min_image_count > capabilities.maxImageCount
    ) {
        min_image_count = capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR swapchain_create_info = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = win_vk->surface,
        .minImageCount = min_image_count,
        .imageFormat = win_vk->surface_format.format,
        .imageColorSpace = win_vk->surface_format.colorSpace,
        .imageExtent = (VkExtent2D){
            .width = surface_width,
            .height = surface_height
        },
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = capabilities.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = present_mode,
        .clipped = true,
    };

    VkResult res = vkCreateSwapchainKHR(
        vk_state.device, &swapchain_create_info,
        NULL, &win_vk->swapchain
    );

    if (res != VK_SUCCESS) {
        error_emit("Failed to create Vulkan swap chain for window");
        return false;
    }

    vkGetSwapchainImagesKHR(
        vk_state.device, win_vk->swapchain,
        &win_vk->swapchain_img_count, NULL
    );

    win_vk->swapchain_imgs = PUSH_ARRAY(
        arena, VkImage, win_vk->swapchain_img_count
    );

    vkGetSwapchainImagesKHR(
        vk_state.device, win_vk->swapchain,
        &win_vk->swapchain_img_count, win_vk->swapchain_imgs
    );

    win_vk->swapchain_img_views = PUSH_ARRAY(
        arena, VkImageView, win_vk->swapchain_img_count
    );

    VkImageViewCreateInfo img_view_create_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = win_vk->surface_format.format,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .levelCount = 1,
            .layerCount = 1,
        }
    };

    for (u32 i = 0; i < win_vk->swapchain_img_count; i++) {
        img_view_create_info.image = win_vk->swapchain_imgs[i];

        vkCreateImageView(
            vk_state.device, &img_view_create_info,
            NULL, &win_vk->swapchain_img_views[i]
        );
    }

    return true;
}

void _win_vk_unequip_gfx(window* win, win_vk_local_state* win_vk) {
    if (win == NULL || win_vk == NULL) { return; }

    if (win_vk->swapchain_img_views != NULL) {
        for (u32 i = 0; i < win_vk->swapchain_img_count; i++) {
            if (win_vk->swapchain_img_views[i] == NULL) {
                continue;
            }

            vkDestroyImageView(
                vk_state.device, win_vk->swapchain_img_views[i], NULL
            );
        }
    }

    if (win_vk->swapchain != NULL) {
        vkDestroySwapchainKHR(vk_state.device, win_vk->swapchain, NULL);
    }

    if (win_vk->surface != NULL) {
        vkDestroySurfaceKHR(vk_state.instance, win_vk->surface, NULL);
    }
}

VkSurfaceFormatKHR _vk_choose_format(VkSurfaceKHR surface) {
    mem_arena_temp scratch = arena_scratch_get(NULL, 0);

    u32 num_formats = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(
        vk_state.physical_device, surface,
        &num_formats, NULL
    );

    VkSurfaceFormatKHR* formats = PUSH_ARRAY(
        scratch.arena, VkSurfaceFormatKHR, num_formats
    );
    vkGetPhysicalDeviceSurfaceFormatsKHR(
        vk_state.physical_device, surface,
        &num_formats, formats
    );

    VkSurfaceFormatKHR out = formats[0];

    for (u32 i = 0; i < num_formats; i++) {
        if (
            formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
            (
                formats[i].format == VK_FORMAT_B8G8R8A8_SRGB ||
                formats[i].format == VK_FORMAT_R8G8B8A8_SRGB  
            )
        ) {
            out = formats[i];
            break;
        }
    }

    arena_scratch_release(scratch);

    return out;
}

VkPresentModeKHR _vk_choose_present_mode(VkSurfaceKHR surface) {
    mem_arena_temp scratch = arena_scratch_get(NULL, 0);

    u32 num_modes = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(
        vk_state.physical_device, surface, &num_modes, NULL
    );

    VkPresentModeKHR* modes = PUSH_ARRAY(
        scratch.arena, VkPresentModeKHR, num_modes
    );
    vkGetPhysicalDeviceSurfacePresentModesKHR(
        vk_state.physical_device, surface, &num_modes, modes
    );

    // Prefer mailbox but default to FIFO
    VkPresentModeKHR out = VK_PRESENT_MODE_FIFO_KHR;

    for (u32 i = 0; i < num_modes; i++) {
        if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) {
            out = modes[i];
            break;
        }
    }

    arena_scratch_release(scratch);

    return out;
}
