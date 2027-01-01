
// Global program level state
typedef struct {
    VkInstance instance;
    VkPhysicalDevice physical_device;
    
    VkDevice device;
    
    VkQueue queue;
    u32 queue_family;

    b8 initialized;
} win_vk_global_state;

// Per-window state
typedef struct {
    VkSurfaceKHR surface;
    VkSurfaceFormatKHR surface_format;

    VkSwapchainKHR swapchain;

    u32 swapchain_img_count;
    VkImage* swapchain_imgs;
    VkImageView* swapchain_img_views;
} win_vk_local_state;

win_vk_global_state vk_state = { 0 };

// The surface must be created before calling this function because surface 
// creation is platform-dependent
b32 _win_vk_equip_gfx(
    mem_arena* arena, window* win, win_vk_local_state* win_vk
);

void _win_vk_unequip_gfx(window* win, win_vk_local_state* win_vk);

