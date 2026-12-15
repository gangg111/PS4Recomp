// SPDX-License-Identifier: GPL-2.0-or-later
// Spike A, krok 6: trójkąt Vulkan na ANativeWindow (NativeActivity, bez Javy).
// Loguje do logcat (tag SPIKEA): format i rozmiar swapchaina, currentTransform, fps.
#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define VK_USE_PLATFORM_ANDROID_KHR
#include <vulkan/vulkan.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "SPIKEA", __VA_ARGS__)
#define CHECK(x)                                                                    \
    do {                                                                            \
        VkResult r_ = (x);                                                          \
        if (r_ != VK_SUCCESS) {                                                     \
            LOG("BLAD %s:%d %s -> %d", __FILE__, __LINE__, #x, (int)r_);            \
            return -1;                                                              \
        }                                                                           \
    } while (0)

static const uint32_t kVert[] =
#include "tri.vert.inc"
    ;
static const uint32_t kFrag[] =
#include "tri.frag.inc"
    ;

#define MAX_IMG 8

static struct {
    VkInstance inst;
    VkPhysicalDevice pd;
    VkDevice dev;
    VkQueue q;
    uint32_t qf;
    VkSurfaceKHR surf;
    VkSwapchainKHR sc;
    VkFormat fmt;
    VkExtent2D ext;
    uint32_t n;
    VkImage img[MAX_IMG];
    VkImageView view[MAX_IMG];
    VkFramebuffer fb[MAX_IMG];
    VkCommandBuffer cb[MAX_IMG];
    VkSemaphore done[MAX_IMG];
    VkRenderPass rp;
    VkPipelineLayout pl;
    VkPipeline pipe;
    VkCommandPool pool;
    VkSemaphore acq;
    VkFence fence;
    int ready;
    uint64_t frames;
    double t_start, t_last;
    uint64_t frames_last;
} S;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int init_device(void) {
    const char *iext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "ps4recomp-spike-a";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = iext;
    CHECK(vkCreateInstance(&ici, NULL, &S.inst));
    uint32_t n = 1;
    vkEnumeratePhysicalDevices(S.inst, &n, &S.pd);
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(S.pd, &p);
    LOG("urzadzenie %s", p.deviceName);

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(S.pd, &qn, NULL);
    VkQueueFamilyProperties qp[16];
    if (qn > 16) qn = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(S.pd, &qn, qp);
    S.qf = 0;
    for (uint32_t i = 0; i < qn; i++)
        if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            S.qf = i;
            break;
        }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = S.qf;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char *dext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dext;
    CHECK(vkCreateDevice(S.pd, &dci, NULL, &S.dev));
    vkGetDeviceQueue(S.dev, S.qf, 0, &S.q);

    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = S.qf;
    CHECK(vkCreateCommandPool(S.dev, &pci, NULL, &S.pool));
    VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    CHECK(vkCreateSemaphore(S.dev, &sci, NULL, &S.acq));
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    CHECK(vkCreateFence(S.dev, &fci, NULL, &S.fence));
    return 0;
}

static VkShaderModule shader(const uint32_t *code, size_t size) {
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = size;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(S.dev, &ci, NULL, &m);
    return m;
}

static int create_swapchain(ANativeWindow *win) {
    VkAndroidSurfaceCreateInfoKHR asi = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    asi.window = win;
    CHECK(vkCreateAndroidSurfaceKHR(S.inst, &asi, NULL, &S.surf));
    VkBool32 sup = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(S.pd, S.qf, S.surf, &sup);
    VkSurfaceCapabilitiesKHR caps;
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(S.pd, S.surf, &caps));
    uint32_t fn = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(S.pd, S.surf, &fn, NULL);
    VkSurfaceFormatKHR fm[32];
    if (fn > 32) fn = 32;
    vkGetPhysicalDeviceSurfaceFormatsKHR(S.pd, S.surf, &fn, fm);
    S.fmt = fm[0].format;
    for (uint32_t i = 0; i < fn; i++)
        if (fm[i].format == VK_FORMAT_R8G8B8A8_UNORM) S.fmt = fm[i].format;
    S.ext = caps.currentExtent;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    uint32_t want = caps.minImageCount + 1;
    if (caps.maxImageCount && want > caps.maxImageCount) want = caps.maxImageCount;
    LOG("powierzchnia support=%u ext=%ux%u transform=0x%x supportedTransforms=0x%x minImg=%u fmt=%d formats=%u",
        sup, S.ext.width, S.ext.height, caps.currentTransform, caps.supportedTransforms, caps.minImageCount,
        (int)S.fmt, fn);

    VkSwapchainCreateInfoKHR sci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = S.surf;
    sci.minImageCount = want;
    sci.imageFormat = S.fmt;
    sci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sci.imageExtent = S.ext;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform; // pre-transform po stronie aplikacji: do zrobienia w hoście
    sci.compositeAlpha = alpha;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    CHECK(vkCreateSwapchainKHR(S.dev, &sci, NULL, &S.sc));
    S.n = MAX_IMG;
    CHECK(vkGetSwapchainImagesKHR(S.dev, S.sc, &S.n, S.img));

    VkAttachmentDescription att = {0};
    att.format = S.fmt;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency dep = {0};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1;
    rpi.pAttachments = &att;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sub;
    rpi.dependencyCount = 1;
    rpi.pDependencies = &dep;
    CHECK(vkCreateRenderPass(S.dev, &rpi, NULL, &S.rp));

    VkShaderModule vs = shader(kVert, sizeof(kVert)), fs = shader(kFrag, sizeof(kFrag));
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = vs;
    st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = fs;
    st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp = {0, 0, (float)S.ext.width, (float)S.ext.height, 0, 1};
    VkRect2D sc = {{0, 0}, S.ext};
    VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.pViewports = &vp;
    vps.scissorCount = 1;
    vps.pScissors = &sc;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = {0};
    cba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    CHECK(vkCreatePipelineLayout(S.dev, &pli, NULL, &S.pl));
    VkGraphicsPipelineCreateInfo gpi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpi.stageCount = 2;
    gpi.pStages = st;
    gpi.pVertexInputState = &vi;
    gpi.pInputAssemblyState = &ia;
    gpi.pViewportState = &vps;
    gpi.pRasterizationState = &rs;
    gpi.pMultisampleState = &ms;
    gpi.pColorBlendState = &cb;
    gpi.layout = S.pl;
    gpi.renderPass = S.rp;
    double t0 = now_s();
    CHECK(vkCreateGraphicsPipelines(S.dev, VK_NULL_HANDLE, 1, &gpi, NULL, &S.pipe));
    LOG("potok utworzony w %.2f ms", (now_s() - t0) * 1e3);
    vkDestroyShaderModule(S.dev, vs, NULL);
    vkDestroyShaderModule(S.dev, fs, NULL);

    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = S.pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = S.n;
    CHECK(vkAllocateCommandBuffers(S.dev, &cai, S.cb));
    for (uint32_t i = 0; i < S.n; i++) {
        VkImageViewCreateInfo ivi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ivi.image = S.img[i];
        ivi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivi.format = S.fmt;
        ivi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivi.subresourceRange.levelCount = 1;
        ivi.subresourceRange.layerCount = 1;
        CHECK(vkCreateImageView(S.dev, &ivi, NULL, &S.view[i]));
        VkFramebufferCreateInfo fbi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fbi.renderPass = S.rp;
        fbi.attachmentCount = 1;
        fbi.pAttachments = &S.view[i];
        fbi.width = S.ext.width;
        fbi.height = S.ext.height;
        fbi.layers = 1;
        CHECK(vkCreateFramebuffer(S.dev, &fbi, NULL, &S.fb[i]));
        VkSemaphoreCreateInfo sci2 = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        CHECK(vkCreateSemaphore(S.dev, &sci2, NULL, &S.done[i]));

        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK(vkBeginCommandBuffer(S.cb[i], &bi));
        VkClearValue clear = {{{0.05f, 0.05f, 0.08f, 1.0f}}};
        VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rbi.renderPass = S.rp;
        rbi.framebuffer = S.fb[i];
        rbi.renderArea.extent = S.ext;
        rbi.clearValueCount = 1;
        rbi.pClearValues = &clear;
        vkCmdBeginRenderPass(S.cb[i], &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(S.cb[i], VK_PIPELINE_BIND_POINT_GRAPHICS, S.pipe);
        vkCmdDraw(S.cb[i], 3, 1, 0, 0);
        vkCmdEndRenderPass(S.cb[i]);
        CHECK(vkEndCommandBuffer(S.cb[i]));
    }
    S.frames = 0;
    S.frames_last = 0;
    S.t_start = S.t_last = now_s();
    S.ready = 1;
    LOG("swapchain gotowy: %u obrazow", S.n);
    return 0;
}

static void destroy_swapchain(void) {
    if (!S.dev) return;
    vkDeviceWaitIdle(S.dev);
    for (uint32_t i = 0; i < S.n; i++) {
        vkDestroyFramebuffer(S.dev, S.fb[i], NULL);
        vkDestroyImageView(S.dev, S.view[i], NULL);
        vkDestroySemaphore(S.dev, S.done[i], NULL);
    }
    if (S.n) vkFreeCommandBuffers(S.dev, S.pool, S.n, S.cb);
    vkDestroyPipeline(S.dev, S.pipe, NULL);
    vkDestroyPipelineLayout(S.dev, S.pl, NULL);
    vkDestroyRenderPass(S.dev, S.rp, NULL);
    vkDestroySwapchainKHR(S.dev, S.sc, NULL);
    vkDestroySurfaceKHR(S.inst, S.surf, NULL);
    S.n = 0;
    S.ready = 0;
}

static void draw(void) {
    vkWaitForFences(S.dev, 1, &S.fence, VK_TRUE, UINT64_MAX);
    uint32_t idx;
    VkResult r = vkAcquireNextImageKHR(S.dev, S.sc, UINT64_MAX, S.acq, VK_NULL_HANDLE, &idx);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        LOG("acquire -> %d", (int)r);
        return;
    }
    vkResetFences(S.dev, 1, &S.fence);
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &S.acq;
    si.pWaitDstStageMask = &ws;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &S.cb[idx];
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &S.done[idx];
    vkQueueSubmit(S.q, 1, &si, S.fence);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &S.done[idx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &S.sc;
    pi.pImageIndices = &idx;
    vkQueuePresentKHR(S.q, &pi);
    S.frames++;
    double t = now_s();
    if (t - S.t_last >= 2.0) {
        LOG("fps=%.1f klatki=%llu", (S.frames - S.frames_last) / (t - S.t_last), (unsigned long long)S.frames);
        S.t_last = t;
        S.frames_last = S.frames;
    }
    if (S.frames == 300)
        LOG("TROJKAT OK: 300 klatek w %.2f s (sredni %.2f ms/klatke)", t - S.t_start,
            (t - S.t_start) * 1e3 / 300.0);
}

static void on_cmd(struct android_app *app, int32_t cmd) {
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (app->window) {
            LOG("okno %dx%d", ANativeWindow_getWidth(app->window), ANativeWindow_getHeight(app->window));
            if (!S.dev && init_device() != 0) return;
            create_swapchain(app->window);
        }
        break;
    case APP_CMD_TERM_WINDOW:
        LOG("koniec okna po %llu klatkach", (unsigned long long)S.frames);
        destroy_swapchain();
        break;
    default:
        break;
    }
}

void android_main(struct android_app *app) {
    app->onAppCmd = on_cmd;
    for (;;) {
        struct android_poll_source *src = NULL;
        int r = ALooper_pollOnce(S.ready ? 0 : -1, NULL, NULL, (void **)&src);
        if (r == ALOOPER_POLL_ERROR) break;
        if (src) src->process(app, src);
        if (app->destroyRequested) {
            destroy_swapchain();
            if (S.dev) vkDestroyDevice(S.dev, NULL);
            if (S.inst) vkDestroyInstance(S.inst, NULL);
            return;
        }
        if (S.ready && r == ALOOPER_POLL_TIMEOUT) draw();
    }
}
