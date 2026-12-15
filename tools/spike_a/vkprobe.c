// SPDX-License-Identifier: GPL-2.0-or-later
// Spike A: Adreno probe for the PS4Recomp Android port.
// Run from `adb shell /data/local/tmp/vkprobe`, no APK needed.
// Prints key=value lines: Vulkan report, selected features and limits, formats,
// host memory import test (VK_EXT_external_memory_host), Vulkan memory exported
// as an fd and mapped at a fixed address, and the cost of mprotect/SIGSEGV
// write tracking.
#include <vulkan/vulkan.h>

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x)                                                                  \
    do {                                                                          \
        VkResult r_ = (x);                                                        \
        if (r_ != VK_SUCCESS) {                                                   \
            printf("error=%s:%d %s -> %d\n", __FILE__, __LINE__, #x, (int)r_);    \
            return 1;                                                             \
        }                                                                         \
    } while (0)

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static VkExtensionProperties *g_ext;
static uint32_t g_ext_n;

static int has_ext(const char *name) {
    for (uint32_t i = 0; i < g_ext_n; i++)
        if (!strcmp(g_ext[i].extensionName, name)) return 1;
    return 0;
}

// Write tracking: the handler unprotects one host page and counts the fault.
static volatile uint64_t g_faults;
static uintptr_t g_page;

static void segv(int sig, siginfo_t *si, void *ctx) {
    (void)sig;
    (void)ctx;
    uintptr_t a = (uintptr_t)si->si_addr & ~(g_page - 1);
    mprotect((void *)a, g_page, PROT_READ | PROT_WRITE);
    g_faults++;
}

static void write_tracking_region(const char *tag, uint8_t *p, size_t size);

static void write_tracking_test(void) {
    const size_t size = 64u << 20;
    uint8_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        printf("wt.error=mmap %d\n", errno);
        return;
    }
    memset(p, 1, size);
    write_tracking_region("wt", p, size);
    munmap(p, size);
}

static void write_tracking_region(const char *tag, uint8_t *p, size_t size) {
    g_page = (uintptr_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0}, old;
    sa.sa_sigaction = segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, &old);

    // Pass 1: a write every 4 KB (PS4 page granularity), whole region protected.
    mprotect(p, size, PROT_READ);
    g_faults = 0;
    double t0 = now_ns();
    for (size_t off = 0; off < size; off += 4096) p[off] = 2;
    double t1 = now_ns();
    uint64_t f4 = g_faults;

    // Pass 2: a write every host page: the pure cost of one fault.
    mprotect(p, size, PROT_READ);
    g_faults = 0;
    double t2 = now_ns();
    for (size_t off = 0; off < size; off += g_page) p[off] = 3;
    double t3 = now_ns();
    uint64_t fp = g_faults;

    sigaction(SIGSEGV, &old, NULL);
    printf("%s.host_page=%lu\n", tag, (unsigned long)g_page);
    printf("%s.region_mb=%zu\n", tag, size >> 20);
    printf("%s.writes_4k=%zu faults_4k=%llu total_ms=%.2f\n", tag, size / 4096, (unsigned long long)f4,
           (t1 - t0) / 1e6);
    printf("%s.faults_hostpage=%llu ns_per_fault=%.0f\n", tag, (unsigned long long)fp,
           fp ? (t3 - t2) / fp : 0.0);
    // PS4 pages (4 KB) invalidated per fault: >1 means false invalidations.
    printf("%s.guest_pages_per_fault=%lu\n", tag, (unsigned long)(g_page / 4096));
}

static const struct {
    VkFormat f;
    const char *name;
} kFormats[] = {
    {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, "BC1_RGBA_UNORM"},
    {VK_FORMAT_BC2_UNORM_BLOCK, "BC2_UNORM"},
    {VK_FORMAT_BC3_UNORM_BLOCK, "BC3_UNORM"},
    {VK_FORMAT_BC4_UNORM_BLOCK, "BC4_UNORM"},
    {VK_FORMAT_BC5_UNORM_BLOCK, "BC5_UNORM"},
    {VK_FORMAT_BC6H_UFLOAT_BLOCK, "BC6H_UFLOAT"},
    {VK_FORMAT_BC7_UNORM_BLOCK, "BC7_UNORM"},
    {VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"},
    {VK_FORMAT_R8G8B8A8_SRGB, "R8G8B8A8_SRGB"},
    {VK_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM"},
    {VK_FORMAT_A2B10G10R10_UNORM_PACK32, "A2B10G10R10_UNORM"},
    {VK_FORMAT_B10G11R11_UFLOAT_PACK32, "B10G11R11_UFLOAT"},
    {VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, "E5B9G9R9_UFLOAT"},
    {VK_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT"},
    {VK_FORMAT_R16G16B16A16_UNORM, "R16G16B16A16_UNORM"},
    {VK_FORMAT_R32G32B32A32_SFLOAT, "R32G32B32A32_SFLOAT"},
    {VK_FORMAT_R32_SFLOAT, "R32_SFLOAT"},
    {VK_FORMAT_R32_UINT, "R32_UINT"},
    {VK_FORMAT_D16_UNORM, "D16_UNORM"},
    {VK_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT"},
    {VK_FORMAT_D32_SFLOAT, "D32_SFLOAT"},
    {VK_FORMAT_D32_SFLOAT_S8_UINT, "D32_SFLOAT_S8_UINT"},
};

static const char *kWatchExt[] = {
    "VK_EXT_external_memory_host",     "VK_EXT_provoking_vertex",
    "VK_EXT_extended_dynamic_state3",  "VK_EXT_vertex_input_dynamic_state",
    "VK_EXT_descriptor_indexing",      "VK_KHR_shader_atomic_int64",
    "VK_EXT_shader_atomic_float",      "VK_EXT_custom_border_color",
    "VK_EXT_depth_clip_control",       "VK_EXT_depth_clip_enable",
    "VK_EXT_robustness2",              "VK_KHR_dynamic_rendering",
    "VK_EXT_graphics_pipeline_library", "VK_EXT_primitive_topology_list_restart",
    "VK_KHR_maintenance4",             "VK_KHR_maintenance5",
    "VK_EXT_shader_stencil_export",    "VK_EXT_transform_feedback",
    "VK_KHR_push_descriptor",          "VK_EXT_color_write_enable",
};

static int host_import_test(VkPhysicalDevice pd, uint32_t qfam, VkDeviceSize align) {
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char *exts[] = {"VK_EXT_external_memory_host"};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = exts;
    VkDevice dev;
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    PFN_vkGetMemoryHostPointerPropertiesEXT getHostProps =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");

    const VkDeviceSize size = 16u << 20;
    size_t al = align > 4096 ? (size_t)align : 4096;
    void *host = mmap(NULL, size + al, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint32_t *ptr = (uint32_t *)(((uintptr_t)host + al - 1) & ~(uintptr_t)(al - 1));
    memset(ptr, 0, size);

    VkMemoryHostPointerPropertiesEXT hp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VkResult r = getHostProps(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &hp);
    printf("hostimport.props_result=%d memoryTypeBits=0x%x\n", (int)r, hp.memoryTypeBits);
    if (r != VK_SUCCESS || !hp.memoryTypeBits) {
        printf("hostimport.ok=0\n");
        vkDestroyDevice(dev, NULL);
        return 0;
    }

    VkExternalMemoryBufferCreateInfo ebi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ebi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.pNext = &ebi;
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buf;
    CHECK(vkCreateBuffer(dev, &bci, NULL, &buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    uint32_t bits = mr.memoryTypeBits & hp.memoryTypeBits, type = 0;
    while (type < 32 && !(bits & (1u << type))) type++;
    printf("hostimport.memtype=%u bufbits=0x%x\n", type, mr.memoryTypeBits);
    if (type == 32) {
        printf("hostimport.ok=0 reason=no_common_memtype\n");
        vkDestroyDevice(dev, NULL);
        return 0;
    }
    VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    imp.pHostPointer = ptr;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &imp;
    mai.allocationSize = size;
    mai.memoryTypeIndex = type;
    VkDeviceMemory mem;
    r = vkAllocateMemory(dev, &mai, NULL, &mem);
    printf("hostimport.alloc_result=%d\n", (int)r);
    if (r != VK_SUCCESS) {
        printf("hostimport.ok=0\n");
        vkDestroyBuffer(dev, buf, NULL);
        vkDestroyDevice(dev, NULL);
        return 0;
    }
    CHECK(vkBindBufferMemory(dev, buf, mem, 0));

    VkQueue q;
    vkGetDeviceQueue(dev, qfam, 0, &q);
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = qfam;
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb, &bi));
    vkCmdFillBuffer(cb, buf, 0, size, 0xC0FFEE11u);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
                         NULL, 0, NULL);
    CHECK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    double t0 = now_ns();
    CHECK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(q));
    double t1 = now_ns();
    size_t bad = 0;
    for (size_t i = 0; i < size / 4; i++)
        if (ptr[i] != 0xC0FFEE11u) bad++;
    printf("hostimport.fill_ms=%.3f mismatched_words=%zu\n", (t1 - t0) / 1e6, bad);
    printf("hostimport.ok=%d\n", bad == 0);

    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    return 0;
}

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

// CPU bandwidth on a region: read (u64 sum) and write (memset), GB/s.
static void bandwidth(const char *tag, void *p, size_t size) {
    volatile uint64_t sink = 0;
    const uint64_t *q = (const uint64_t *)p;
    double best_r = 1e30, best_w = 1e30;
    for (int rep = 0; rep < 5; rep++) {
        double t0 = now_ns();
        uint64_t s = 0;
        for (size_t i = 0; i < size / 8; i++) s += q[i];
        sink += s;
        double t1 = now_ns();
        memset(p, rep, size);
        double t2 = now_ns();
        if (t1 - t0 < best_r) best_r = t1 - t0;
        if (t2 - t1 < best_w) best_w = t2 - t1;
    }
    printf("%s.read_gbs=%.2f write_gbs=%.2f\n", tag, size / best_r, size / best_w);
    (void)sink;
}

// The reverse of external_memory_host: Vulkan allocates the memory, exports
// it as an fd, and the CPU maps the fd at a fixed address (like guest RAM).
static int fd_map_test(VkPhysicalDevice pd, uint32_t qfam) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        printf("memtype.%u=flags:0x%x heap:%u\n", i, mp.memoryTypes[i].propertyFlags, mp.memoryTypes[i].heapIndex);

    VkPhysicalDeviceExternalBufferInfo ebq = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    ebq.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    ebq.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkExternalBufferProperties ebp = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferProperties(pd, &ebq, &ebp);
    printf("fdmap.opaque_fd_features=0x%x\n", ebp.externalMemoryProperties.externalMemoryFeatures);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char *exts[] = {"VK_KHR_external_memory_fd"};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = exts;
    VkDevice dev;
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    PFN_vkGetMemoryFdKHR getFd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdKHR");

    const VkDeviceSize size = 16u << 20;
    VkExternalMemoryBufferCreateInfo ebi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
    ebi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.pNext = &ebi;
    bci.size = size;
    bci.usage = ebq.usage;
    VkBuffer buf;
    CHECK(vkCreateBuffer(dev, &bci, NULL, &buf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);

    // Preference: HOST_VISIBLE|COHERENT|CACHED, then HOST_VISIBLE|COHERENT.
    const VkMemoryPropertyFlags want[2] = {
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
    uint32_t type = 32;
    for (int w = 0; w < 2 && type == 32; w++)
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((mr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want[w]) == want[w]) {
                type = i;
                break;
            }
    printf("fdmap.bufbits=0x%x memtype=%u\n", mr.memoryTypeBits, type);
    if (type == 32) {
        printf("fdmap.ok=0 reason=no_host_visible_type\n");
        vkDestroyBuffer(dev, buf, NULL);
        vkDestroyDevice(dev, NULL);
        return 0;
    }

    // opaque_fd_features 0x1 = DEDICATED_ONLY on Adreno: allocation dedicated to the buffer.
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    ded.buffer = buf;
    VkExportMemoryAllocateInfo exp = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    exp.pNext = &ded;
    exp.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mai.pNext = &exp;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = type;
    VkDeviceMemory mem;
    CHECK(vkAllocateMemory(dev, &mai, NULL, &mem));
    CHECK(vkBindBufferMemory(dev, buf, mem, 0));

    VkMemoryGetFdInfoKHR gfi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
    gfi.memory = mem;
    gfi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    int fd = -1;
    VkResult r = getFd(dev, &gfi, &fd);
    printf("fdmap.getfd_result=%d fd=%d\n", (int)r, fd);

    // Fixed address below 1 TiB, like guest RAM.
    void *want_addr = (void *)(uintptr_t)0x6000000000ull;
    uint8_t *cpu = MAP_FAILED;
    if (r == VK_SUCCESS)
        cpu = mmap(want_addr, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
    printf("fdmap.mmap=%s errno=%d addr=%p fixed=%d\n", cpu == MAP_FAILED ? "fail" : "ok",
           cpu == MAP_FAILED ? errno : 0, (void *)cpu, cpu == (uint8_t *)want_addr);

    if (cpu != MAP_FAILED) {
        const size_t half = size / 2;
        uint32_t *w = (uint32_t *)cpu;
        for (size_t i = 0; i < half / 4; i++) w[i] = (uint32_t)(i * 2654435761u);
        memset(cpu + half, 0, half);

        VkQueue q;
        vkGetDeviceQueue(dev, qfam, 0, &q);
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.queueFamilyIndex = qfam;
        VkCommandPool pool;
        CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));
        VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cb;
        CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK(vkBeginCommandBuffer(cb, &bi));
        VkMemoryBarrier hb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        hb.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
        hb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &hb, 0, NULL, 0,
                             NULL);
        VkBufferCopy rg = {0, half, half};
        vkCmdCopyBuffer(cb, buf, buf, 1, &rg);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                             NULL);
        CHECK(vkEndCommandBuffer(cb));
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        CHECK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
        CHECK(vkQueueWaitIdle(q));
        size_t bad = 0;
        const uint32_t *out = (const uint32_t *)(cpu + half);
        for (size_t i = 0; i < half / 4; i++)
            if (out[i] != (uint32_t)(i * 2654435761u)) bad++;
        printf("fdmap.cpu_to_gpu_to_cpu_mismatched=%zu\n", bad);
        printf("fdmap.ok=%d\n", bad == 0);
        bandwidth("fdmap.cpu", cpu, size);
        write_tracking_region("fdmap.wt", cpu, size);
        vkDestroyCommandPool(dev, pool, NULL);
        munmap(cpu, size);
    } else {
        printf("fdmap.ok=0\n");
    }

    void *anon = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(anon, 1, size);
    bandwidth("anon.cpu", anon, size);
    munmap(anon, size);

    if (fd >= 0) close(fd);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    return 0;
}

int main(void) {
    uint32_t iver = VK_API_VERSION_1_0;
    vkEnumerateInstanceVersion(&iver);
    printf("instance.api=%u.%u.%u\n", VK_API_VERSION_MAJOR(iver), VK_API_VERSION_MINOR(iver),
           VK_API_VERSION_PATCH(iver));

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "ps4recomp-spike-a";
    app.apiVersion = iver >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : iver;
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    CHECK(vkCreateInstance(&ici, NULL, &inst));

    uint32_t n = 1;
    VkPhysicalDevice pd;
    VkResult er = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if (n == 0 || (er != VK_SUCCESS && er != VK_INCOMPLETE)) {
        printf("error=no_physical_device\n");
        return 1;
    }

    VkPhysicalDeviceExternalMemoryHostPropertiesEXT emh = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &emh;
    vkGetPhysicalDeviceProperties2(pd, &p2);
    VkPhysicalDeviceProperties *p = &p2.properties;
    printf("device.name=%s\n", p->deviceName);
    printf("device.api=%u.%u.%u\n", VK_API_VERSION_MAJOR(p->apiVersion), VK_API_VERSION_MINOR(p->apiVersion),
           VK_API_VERSION_PATCH(p->apiVersion));
    printf("device.driver=0x%x vendor=0x%x id=0x%x\n", p->driverVersion, p->vendorID, p->deviceID);

    vkEnumerateDeviceExtensionProperties(pd, NULL, &g_ext_n, NULL);
    g_ext = calloc(g_ext_n, sizeof(*g_ext));
    vkEnumerateDeviceExtensionProperties(pd, NULL, &g_ext_n, g_ext);
    printf("ext.count=%u\n", g_ext_n);
    for (size_t i = 0; i < sizeof(kWatchExt) / sizeof(kWatchExt[0]); i++)
        printf("ext.%s=%d\n", kWatchExt[i], has_ext(kWatchExt[i]));
    for (uint32_t i = 0; i < g_ext_n; i++) printf("extall=%s\n", g_ext[i].extensionName);

    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    int have12 = p->apiVersion >= VK_API_VERSION_1_2;
    if (have12) f2.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    VkPhysicalDeviceFeatures *f = &f2.features;
    printf("feat.geometryShader=%u\n", f->geometryShader);
    printf("feat.tessellationShader=%u\n", f->tessellationShader);
    printf("feat.wideLines=%u\n", f->wideLines);
    printf("feat.largePoints=%u\n", f->largePoints);
    printf("feat.dualSrcBlend=%u\n", f->dualSrcBlend);
    printf("feat.logicOp=%u\n", f->logicOp);
    printf("feat.depthClamp=%u\n", f->depthClamp);
    printf("feat.depthBiasClamp=%u\n", f->depthBiasClamp);
    printf("feat.fillModeNonSolid=%u\n", f->fillModeNonSolid);
    printf("feat.multiViewport=%u\n", f->multiViewport);
    printf("feat.independentBlend=%u\n", f->independentBlend);
    printf("feat.textureCompressionBC=%u\n", f->textureCompressionBC);
    printf("feat.textureCompressionASTC_LDR=%u\n", f->textureCompressionASTC_LDR);
    printf("feat.shaderFloat64=%u\n", f->shaderFloat64);
    printf("feat.shaderInt64=%u\n", f->shaderInt64);
    printf("feat.shaderInt16=%u\n", f->shaderInt16);
    printf("feat.shaderStorageImageWriteWithoutFormat=%u\n", f->shaderStorageImageWriteWithoutFormat);
    printf("feat.shaderStorageImageReadWithoutFormat=%u\n", f->shaderStorageImageReadWithoutFormat);
    printf("feat.vertexPipelineStoresAndAtomics=%u\n", f->vertexPipelineStoresAndAtomics);
    printf("feat.fragmentStoresAndAtomics=%u\n", f->fragmentStoresAndAtomics);
    printf("feat.imageCubeArray=%u\n", f->imageCubeArray);
    printf("feat.sampleRateShading=%u\n", f->sampleRateShading);
    printf("feat.shaderClipDistance=%u\n", f->shaderClipDistance);
    printf("feat.shaderCullDistance=%u\n", f->shaderCullDistance);
    if (have12) {
        printf("feat12.shaderBufferInt64Atomics=%u\n", f12.shaderBufferInt64Atomics);
        printf("feat12.shaderSharedInt64Atomics=%u\n", f12.shaderSharedInt64Atomics);
        printf("feat12.shaderFloat16=%u\n", f12.shaderFloat16);
        printf("feat12.shaderInt8=%u\n", f12.shaderInt8);
        printf("feat12.descriptorIndexing=%u\n", f12.descriptorIndexing);
        printf("feat12.descriptorBindingPartiallyBound=%u\n", f12.descriptorBindingPartiallyBound);
        printf("feat12.runtimeDescriptorArray=%u\n", f12.runtimeDescriptorArray);
        printf("feat12.bufferDeviceAddress=%u\n", f12.bufferDeviceAddress);
        printf("feat12.timelineSemaphore=%u\n", f12.timelineSemaphore);
        printf("feat12.scalarBlockLayout=%u\n", f12.scalarBlockLayout);
        printf("feat12.storageBuffer8BitAccess=%u\n", f12.storageBuffer8BitAccess);
        printf("feat12.vulkanMemoryModel=%u\n", f12.vulkanMemoryModel);
    }

    VkPhysicalDeviceLimits *l = &p->limits;
    printf("limit.maxPushConstantsSize=%u\n", l->maxPushConstantsSize);
    printf("limit.maxPerStageDescriptorSamplers=%u\n", l->maxPerStageDescriptorSamplers);
    printf("limit.maxPerStageDescriptorUniformBuffers=%u\n", l->maxPerStageDescriptorUniformBuffers);
    printf("limit.maxPerStageDescriptorStorageBuffers=%u\n", l->maxPerStageDescriptorStorageBuffers);
    printf("limit.maxPerStageDescriptorSampledImages=%u\n", l->maxPerStageDescriptorSampledImages);
    printf("limit.maxPerStageDescriptorStorageImages=%u\n", l->maxPerStageDescriptorStorageImages);
    printf("limit.maxPerStageResources=%u\n", l->maxPerStageResources);
    printf("limit.maxBoundDescriptorSets=%u\n", l->maxBoundDescriptorSets);
    printf("limit.maxVertexInputAttributes=%u\n", l->maxVertexInputAttributes);
    printf("limit.maxColorAttachments=%u\n", l->maxColorAttachments);
    printf("limit.maxComputeSharedMemorySize=%u\n", l->maxComputeSharedMemorySize);
    printf("limit.maxComputeWorkGroupInvocations=%u\n", l->maxComputeWorkGroupInvocations);
    printf("limit.maxImageDimension2D=%u\n", l->maxImageDimension2D);
    printf("limit.maxStorageBufferRange=%u\n", l->maxStorageBufferRange);
    printf("limit.minStorageBufferOffsetAlignment=%llu\n", (unsigned long long)l->minStorageBufferOffsetAlignment);
    printf("limit.minUniformBufferOffsetAlignment=%llu\n", (unsigned long long)l->minUniformBufferOffsetAlignment);
    printf("limit.lineWidthRange=%.1f-%.1f\n", l->lineWidthRange[0], l->lineWidthRange[1]);
    printf("ext_mem_host.minImportedHostPointerAlignment=%llu\n",
           (unsigned long long)emh.minImportedHostPointerAlignment);

    for (size_t i = 0; i < sizeof(kFormats) / sizeof(kFormats[0]); i++) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(pd, kFormats[i].f, &fp);
        VkFormatFeatureFlags o = fp.optimalTilingFeatures;
        printf("fmt.%s=sampled:%d color:%d blend:%d depth:%d storage:%d raw=0x%x\n", kFormats[i].name,
               !!(o & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT), !!(o & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT),
               !!(o & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT),
               !!(o & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT), !!(o & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT),
               o);
    }

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, NULL);
    VkQueueFamilyProperties *qp = calloc(qn, sizeof(*qp));
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qp);
    uint32_t gfx = 0;
    for (uint32_t i = 0; i < qn; i++) {
        printf("queue.%u=flags:0x%x count:%u\n", i, qp[i].queueFlags, qp[i].queueCount);
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && !gfx) gfx = i + 1;
    }

    if (has_ext("VK_EXT_external_memory_host") && gfx)
        host_import_test(pd, gfx - 1, emh.minImportedHostPointerAlignment);
    else
        printf("hostimport.ok=0 reason=extension_missing\n");
    if (has_ext("VK_KHR_external_memory_fd") && gfx) fd_map_test(pd, gfx - 1);

    write_tracking_test();
    vkDestroyInstance(inst, NULL);
    printf("done=1\n");
    return 0;
}
