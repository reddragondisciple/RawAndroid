#include "astro/stack.h"
#include "astro/drizzle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "astro/mmap_file.h"
#include "gpu_params.h"

#ifdef ASTRO_HAVE_VULKAN
#include <vulkan/vulkan.h>
#include "astro/stack_comp_spv.h"
#include "astro/drizzle_comp_spv.h"

#include <cstdio>
#endif

namespace astro {

#ifdef ASTRO_HAVE_VULKAN

namespace {

struct VkStack {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsLayout = VK_NULL_HANDLE;
    VkDescriptorPool dsPool = VK_NULL_HANDLE;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkShaderModule shader = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkShaderModule drizzleShader = VK_NULL_HANDLE;
    VkPipeline drizzlePipeline = VK_NULL_HANDLE;

    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };
    std::vector<Buffer> buffers;
    VkDeviceSize maxFrameBytes = 0;
    size_t canvasPixels = 0;
    Buffer* frameBuf = nullptr;
    Buffer* sumBuf = nullptr;
    Buffer* sumSqBuf = nullptr;
    Buffer* countBuf = nullptr;
    Buffer* meanBuf = nullptr;
    Buffer* sdBuf = nullptr;
    Buffer* extraBuf = nullptr;
    Buffer* paramsBuf = nullptr;

    void destroyBuffer(Buffer& b) {
        if (b.mapped && device != VK_NULL_HANDLE && b.mem != VK_NULL_HANDLE) {
            vkUnmapMemory(device, b.mem);
        }
        if (b.buffer != VK_NULL_HANDLE && device != VK_NULL_HANDLE)
            vkDestroyBuffer(device, b.buffer, nullptr);
        if (b.mem != VK_NULL_HANDLE && device != VK_NULL_HANDLE)
            vkFreeMemory(device, b.mem, nullptr);
        b = Buffer{};
    }

    void shutdown() {
        if (device != VK_NULL_HANDLE) vkDeviceWaitIdle(device);
        for (auto& b : buffers) destroyBuffer(b);
        buffers.clear();
        if (device != VK_NULL_HANDLE) {
            if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
            if (drizzlePipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, drizzlePipeline, nullptr);
            if (pipeLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, pipeLayout, nullptr);
            if (shader != VK_NULL_HANDLE) vkDestroyShaderModule(device, shader, nullptr);
            if (drizzleShader != VK_NULL_HANDLE) vkDestroyShaderModule(device, drizzleShader, nullptr);
            if (dsPool != VK_NULL_HANDLE) vkDestroyDescriptorPool(device, dsPool, nullptr);
            if (dsLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device, dsLayout, nullptr);
            if (cmdPool != VK_NULL_HANDLE) vkDestroyCommandPool(device, cmdPool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance != VK_NULL_HANDLE) vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
        device = VK_NULL_HANDLE;
        pipeline = VK_NULL_HANDLE;
        drizzlePipeline = VK_NULL_HANDLE;
        pipeLayout = VK_NULL_HANDLE;
        shader = VK_NULL_HANDLE;
        drizzleShader = VK_NULL_HANDLE;
        dsPool = VK_NULL_HANDLE;
        dsLayout = VK_NULL_HANDLE;
        cmdPool = VK_NULL_HANDLE;
        frameBuf = sumBuf = sumSqBuf = countBuf = meanBuf = sdBuf = extraBuf = paramsBuf = nullptr;
    }
    ~VkStack() { shutdown(); }
};

uint32_t findMemoryType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t typeBits,
                        VkMemoryPropertyFlags required, bool preferDeviceLocal) {
    int bestScore = -1;
    uint32_t best = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) == 0) continue;
        const VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if ((f & required) != required) continue;
        int score = 0;
        if (preferDeviceLocal && (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) score += 4;
        if (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) score += 2;
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    return best;
}

bool selectPhysicalDevice(VkInstance inst, VkPhysicalDevice& outPhys, uint32_t& outFamily,
                          VkPhysicalDeviceProperties& outProps, std::string& err) {
    uint32_t count = 0;
    if (vkEnumeratePhysicalDevices(inst, &count, nullptr) != VK_SUCCESS || count == 0) {
        err = "no Vulkan physical devices";
        return false;
    }
    std::vector<VkPhysicalDevice> devs(count);
    if (vkEnumeratePhysicalDevices(inst, &count, devs.data()) != VK_SUCCESS) {
        err = "vkEnumeratePhysicalDevices failed";
        return false;
    }
    int bestScore = -1;
    for (auto d : devs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d, &props);
        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> qp(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qCount, qp.data());
        int family = -1;
        for (uint32_t i = 0; i < qCount; ++i) {
            if ((qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && qp[i].queueCount > 0) {
                family = static_cast<int>(i);
                if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break; // prefer a graphics+compute queue
            }
        }
        if (family < 0) continue;
        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 30;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 20;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score += 10;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) score += 0;
        if (score > bestScore) {
            bestScore = score;
            outPhys = d;
            outFamily = static_cast<uint32_t>(family);
            outProps = props;
        }
    }
    if (bestScore < 0) {
        err = "no Vulkan device with a compute queue";
        return false;
    }
    return true;
}

std::string vulkanVersionString(uint32_t v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u", VK_VERSION_MAJOR(v), VK_VERSION_MINOR(v), VK_VERSION_PATCH(v));
    return buf;
}

bool createInstance(VkInstance& inst, std::string& err) {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "astro-core";
    app.applicationVersion = 1;
    app.pEngineName = "astro-core";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    const VkResult r = vkCreateInstance(&ici, nullptr, &inst);
    if (r != VK_SUCCESS) {
        err = "vkCreateInstance failed (VkResult " + std::to_string(static_cast<int>(r)) + ")";
        return false;
    }
    return true;
}

bool createHostBuffer(VkStack& vk, VkDeviceSize size, VkStack::Buffer& out, std::string& err) {
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult r = vkCreateBuffer(vk.device, &bci, nullptr, &out.buffer);
    if (r != VK_SUCCESS) {
        err = "vkCreateBuffer failed (VkResult " + std::to_string(static_cast<int>(r)) + ")";
        return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk.device, out.buffer, &req);
    const uint32_t mt = findMemoryType(vk.memProps, req.memoryTypeBits,
                                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                       true);
    if (mt == UINT32_MAX) {
        err = "no host-visible coherent Vulkan memory type";
        return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = mt;
    r = vkAllocateMemory(vk.device, &mai, nullptr, &out.mem);
    if (r != VK_SUCCESS) {
        err = "vkAllocateMemory failed (" + std::to_string(static_cast<unsigned long long>(req.size / (1024 * 1024))) +
              " MB, VkResult " + std::to_string(static_cast<int>(r)) + ")";
        return false;
    }
    r = vkBindBufferMemory(vk.device, out.buffer, out.mem, 0);
    if (r != VK_SUCCESS) {
        err = "vkBindBufferMemory failed";
        return false;
    }
    r = vkMapMemory(vk.device, out.mem, 0, VK_WHOLE_SIZE, 0, &out.mapped);
    if (r != VK_SUCCESS) {
        err = "vkMapMemory failed";
        return false;
    }
    std::memset(out.mapped, 0, static_cast<size_t>(req.size));
    out.size = size;
    return true;
}

bool buildStackPipeline(VkStack& vk, std::string& err) {
    VkDescriptorSetLayoutBinding bindings[14]{};
    for (int i = 0; i < 14; ++i) {
        bindings[i].binding = static_cast<uint32_t>(i);
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 14;
    dslci.pBindings = bindings;
    VkResult r = vkCreateDescriptorSetLayout(vk.device, &dslci, nullptr, &vk.dsLayout);
    if (r != VK_SUCCESS) {
        err = "vkCreateDescriptorSetLayout failed";
        return false;
    }
    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 14;
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &poolSize;
    r = vkCreateDescriptorPool(vk.device, &dpci, nullptr, &vk.dsPool);
    if (r != VK_SUCCESS) {
        err = "vkCreateDescriptorPool failed";
        return false;
    }
    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = vk.dsPool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &vk.dsLayout;
    r = vkAllocateDescriptorSets(vk.device, &dsai, &vk.ds);
    if (r != VK_SUCCESS) {
        err = "vkAllocateDescriptorSets failed";
        return false;
    }
    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &vk.dsLayout;
    r = vkCreatePipelineLayout(vk.device, &plci, nullptr, &vk.pipeLayout);
    if (r != VK_SUCCESS) {
        err = "vkCreatePipelineLayout failed";
        return false;
    }
    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = kStackCompSpvSize;
    smci.pCode = reinterpret_cast<const uint32_t*>(kStackCompSpv);
    r = vkCreateShaderModule(vk.device, &smci, nullptr, &vk.shader);
    if (r != VK_SUCCESS) {
        err = "vkCreateShaderModule failed";
        return false;
    }
    VkComputePipelineCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = vk.shader;
    cpci.stage.pName = "main";
    cpci.layout = vk.pipeLayout;
    r = vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &cpci, nullptr, &vk.pipeline);
    if (r != VK_SUCCESS) {
        err = "vkCreateComputePipelines failed";
        return false;
    }
    VkShaderModuleCreateInfo dsmci{};
    dsmci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    dsmci.codeSize = kDrizzleCompSpvSize;
    dsmci.pCode = reinterpret_cast<const uint32_t*>(kDrizzleCompSpv);
    r = vkCreateShaderModule(vk.device, &dsmci, nullptr, &vk.drizzleShader);
    if (r != VK_SUCCESS) {
        err = "vkCreateShaderModule(drizzle) failed";
        return false;
    }
    VkComputePipelineCreateInfo dcpci{};
    dcpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    dcpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    dcpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    dcpci.stage.module = vk.drizzleShader;
    dcpci.stage.pName = "main";
    dcpci.layout = vk.pipeLayout;
    r = vkCreateComputePipelines(vk.device, VK_NULL_HANDLE, 1, &dcpci, nullptr, &vk.drizzlePipeline);
    if (r != VK_SUCCESS) {
        err = "vkCreateComputePipelines(drizzle) failed";
        return false;
    }
    return true;
}

}  // namespace

bool vulkanBackendProbe(std::string* info) {
    VkInstance inst = VK_NULL_HANDLE;
    std::string err;
    if (!createInstance(inst, err)) {
        if (info) *info = err;
        return false;
    }
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkPhysicalDeviceProperties props{};
    bool ok = selectPhysicalDevice(inst, phys, family, props, err);
    if (ok && info) *info = std::string(props.deviceName) + " | Vulkan " + vulkanVersionString(props.apiVersion);
    if (!ok && info) *info = err;
    vkDestroyInstance(inst, nullptr);
    return ok;
}

bool stackFramesVulkan(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                       const CfaPattern& cfa, const StackParams& params, StackResult& out,
                       std::string& err, const std::function<void(const StackProgress&)>& progress) {
    if (frames.empty()) {
        err = "no frames to stack";
        return false;
    }
    if (canvasW <= 0 || canvasH <= 0) {
        err = "invalid canvas size";
        return false;
    }
    if (params.method == StackMethod::Median) {
        err = "median stacking is not supported by the Vulkan backend";
        return false;
    }
    const int nFrames = static_cast<int>(frames.size());
    std::vector<MappedU16> maps(nFrames);
    size_t maxFrameBytes = 0;
    for (int i = 0; i < nFrames; ++i) {
        const StackFrame& sf = frames[i];
        if (sf.frameWidth <= 0 || sf.frameHeight <= 0) {
            err = "invalid frame dimensions";
            return false;
        }
        if (!maps[i].open(sf.calibratedPath, static_cast<size_t>(sf.frameWidth) * sf.frameHeight, err))
            return false;
        maxFrameBytes = std::max(maxFrameBytes, gpu::frameByteSize(sf.frameWidth, sf.frameHeight));
    }

    VkStack vk;
    if (!createInstance(vk.instance, err)) return false;
    VkPhysicalDeviceProperties props{};
    if (!selectPhysicalDevice(vk.instance, vk.phys, vk.queueFamily, props, err)) return false;
    vkGetPhysicalDeviceMemoryProperties(vk.phys, &vk.memProps);

    {
        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = vk.queueFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        VkResult r = vkCreateDevice(vk.phys, &dci, nullptr, &vk.device);
        if (r != VK_SUCCESS) {
            err = "vkCreateDevice failed (VkResult " + std::to_string(static_cast<int>(r)) + ")";
            return false;
        }
        vkGetDeviceQueue(vk.device, vk.queueFamily, 0, &vk.queue);
    }
    {
        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.queueFamilyIndex = vk.queueFamily;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        if (vkCreateCommandPool(vk.device, &cpci, nullptr, &vk.cmdPool) != VK_SUCCESS) {
            err = "vkCreateCommandPool failed";
            return false;
        }
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = vk.cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(vk.device, &cbai, &vk.cmd) != VK_SUCCESS) {
            err = "vkAllocateCommandBuffers failed";
            return false;
        }
    }

    const size_t N = static_cast<size_t>(canvasW) * canvasH;
    const VkDeviceSize bytesN = static_cast<VkDeviceSize>(N) * sizeof(float);
    // Reserve capacity so pointers into `buffers` stay valid while appending.
    vk.buffers.reserve(8);
    auto addBuffer = [&](VkDeviceSize bytes, VkStack::Buffer*& slot) -> bool {
        vk.buffers.emplace_back();
        if (!createHostBuffer(vk, bytes, vk.buffers.back(), err)) return false;
        slot = &vk.buffers.back();
        return true;
    };
    if (!addBuffer(static_cast<VkDeviceSize>(maxFrameBytes), vk.frameBuf)) return false;
    if (!addBuffer(bytesN, vk.sumBuf)) return false;
    if (!addBuffer(bytesN, vk.sumSqBuf)) return false;
    if (!addBuffer(bytesN, vk.countBuf)) return false;
    if (!addBuffer(bytesN, vk.meanBuf)) return false;
    if (!addBuffer(bytesN, vk.sdBuf)) return false;
    if (!addBuffer(bytesN, vk.extraBuf)) return false;
    if (!addBuffer(sizeof(gpu::StackParamsGpu), vk.paramsBuf)) return false;
    vk.maxFrameBytes = maxFrameBytes;
    vk.canvasPixels = N;

    if (!buildStackPipeline(vk, err)) return false;

    // Bind all seven storage buffers to the single descriptor set.
    {
        VkDescriptorBufferInfo info[14]{};
        VkBuffer bufs[14] = {vk.frameBuf->buffer, vk.sumBuf->buffer, vk.sumSqBuf->buffer, vk.countBuf->buffer,
                             vk.meanBuf->buffer, vk.sdBuf->buffer, vk.paramsBuf->buffer, vk.extraBuf->buffer,
                             vk.extraBuf->buffer, vk.extraBuf->buffer, vk.extraBuf->buffer, vk.extraBuf->buffer,
                             vk.extraBuf->buffer, vk.extraBuf->buffer};
        VkWriteDescriptorSet writes[14]{};
        for (int i = 0; i < 14; ++i) {
            info[i].buffer = bufs[i];
            info[i].offset = 0;
            info[i].range = VK_WHOLE_SIZE;
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = vk.ds;
            writes[i].dstBinding = static_cast<uint32_t>(i);
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &info[i];
        }
        vkUpdateDescriptorSets(vk.device, 14, writes, 0, nullptr);
    }

    const uint32_t gx = static_cast<uint32_t>((canvasW + gpu::kLocalSizeX - 1) / gpu::kLocalSizeX);
    const uint32_t gy = static_cast<uint32_t>((canvasH + gpu::kLocalSizeY - 1) / gpu::kLocalSizeY);
    const bool sigma = params.method == StackMethod::SigmaClip;
    const int iterations = sigma ? std::max(1, params.iterations) : 0;
    const int totalPasses = nFrames * (1 + iterations);
    int donePasses = 0;
    const auto t0 = std::chrono::steady_clock::now();

    auto dispatch = [&](const gpu::StackParamsGpu& p, const uint16_t* frameData, size_t frameBytes) -> bool {
        std::memcpy(vk.paramsBuf->mapped, &p, sizeof(p));
        if (frameData) {
            if (frameBytes > vk.maxFrameBytes) {
                err = "frame larger than allocated GPU buffer";
                return false;
            }
            std::memcpy(vk.frameBuf->mapped, frameData, frameBytes);
            if (frameBytes < vk.maxFrameBytes) {
                std::memset(static_cast<unsigned char*>(vk.frameBuf->mapped) + frameBytes, 0,
                            static_cast<size_t>(vk.maxFrameBytes - frameBytes));
            }
        }
        vkResetCommandBuffer(vk.cmd, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkResult r = vkBeginCommandBuffer(vk.cmd, &bi);
        if (r != VK_SUCCESS) {
            err = "vkBeginCommandBuffer failed";
            return false;
        }
        vkCmdBindPipeline(vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk.pipeline);
        vkCmdBindDescriptorSets(vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk.pipeLayout, 0, 1, &vk.ds, 0, nullptr);
        vkCmdDispatch(vk.cmd, gx, gy, 1);
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(vk.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        r = vkEndCommandBuffer(vk.cmd);
        if (r != VK_SUCCESS) {
            err = "vkEndCommandBuffer failed";
            return false;
        }
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &vk.cmd;
        r = vkQueueSubmit(vk.queue, 1, &si, VK_NULL_HANDLE);
        if (r != VK_SUCCESS) {
            err = "vkQueueSubmit failed";
            return false;
        }
        r = vkQueueWaitIdle(vk.queue);
        if (r != VK_SUCCESS) {
            err = "vkQueueWaitIdle failed";
            return false;
        }
        return true;
    };

    auto accumulate = [&](int mode) -> bool {
        for (int i = 0; i < nFrames; ++i) {
            if (params.cancel && params.cancel->load()) {
                err = "cancelled";
                return false;
            }
            gpu::StackParamsGpu p;
            gpu::fillParams(p, canvasW, canvasH, frames[i], cfa, mode, 0, params.kappa);
            const size_t bytes = static_cast<size_t>(frames[i].frameWidth) * frames[i].frameHeight * 2u;
            if (!dispatch(p, maps[i].data(), bytes)) return false;
            ++donePasses;
            if (progress) {
                StackProgress pr;
                pr.strip = donePasses;
                pr.strips = totalPasses;
                pr.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                progress(pr);
            }
            if (params.pauseMs > 0 && i + 1 < nFrames)
                std::this_thread::sleep_for(std::chrono::milliseconds(params.pauseMs));
        }
        return true;
    };

    auto finalize = [&](int mode, int doReset) -> bool {
        gpu::StackParamsGpu p;
        gpu::fillParams(p, canvasW, canvasH, frames[0], cfa, mode, doReset, params.kappa);
        return dispatch(p, nullptr, 0);
    };

    if (!sigma) {
        if (!accumulate(gpu::kModeAccumulateRaw)) return false;
        if (!finalize(gpu::kModeFinalizeMean, 0)) return false;
    } else {
        if (!accumulate(gpu::kModeAccumulateRaw)) return false;
        if (!finalize(gpu::kModeFinalizeRaw, 0)) return false;
        for (int it = 0; it < iterations; ++it) {
            if (!accumulate(gpu::kModeAccumulateClipped)) return false;
            const int doReset = (it + 1 < iterations) ? 1 : 0;
            if (!finalize(gpu::kModeFinalizeClipped, doReset)) return false;
        }
    }

    out.canvas.width = canvasW;
    out.canvas.height = canvasH;
    out.cfa = cfa;
    out.master.resize(N);
    out.counts.resize(N);
    std::memcpy(out.master.data(), vk.meanBuf->mapped, static_cast<size_t>(bytesN));
    const uint32_t* cnt = static_cast<const uint32_t*>(vk.countBuf->mapped);
    for (size_t i = 0; i < N; ++i)
        out.counts[i] = static_cast<uint16_t>(std::min<uint32_t>(cnt[i], 65535u));
    out.backendUsed = "vulkan";
    out.backendInfo = std::string(props.deviceName) + " | Vulkan " + vulkanVersionString(props.apiVersion);
    return true;
}


bool stackFramesDrizzleVulkan(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                              const CfaPattern& cfa, const DrizzleParams& params,
                              DrizzleResult& out, std::string& err,
                              const std::function<void(const DrizzleProgress&)>& progress) {
    out = DrizzleResult{};
    if (frames.empty()) { err = "no frames to drizzle"; return false; }
    const int scale = (params.scale >= 2) ? 2 : 1;
    const int outW = canvasW * scale, outH = canvasH * scale;
    const size_t N = static_cast<size_t>(outW) * outH;
    const int nFrames = static_cast<int>(frames.size());
    const bool clip = params.sigmaClip > 1e-6;
    std::vector<MappedU16> maps(nFrames);
    size_t maxFrameBytes = 0;
    for (int i = 0; i < nFrames; ++i) {
        if (!maps[i].open(frames[i].calibratedPath,
                          static_cast<size_t>(frames[i].frameWidth) * frames[i].frameHeight, err))
            return false;
        maxFrameBytes = std::max(maxFrameBytes, gpu::frameByteSize(frames[i].frameWidth, frames[i].frameHeight));
    }
    VkStack vk;
    if (!createInstance(vk.instance, err)) return false;
    VkPhysicalDeviceProperties props{};
    if (!selectPhysicalDevice(vk.instance, vk.phys, vk.queueFamily, props, err)) return false;
    vkGetPhysicalDeviceMemoryProperties(vk.phys, &vk.memProps);
    {
        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = vk.queueFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        if (vkCreateDevice(vk.phys, &dci, nullptr, &vk.device) != VK_SUCCESS) {
            err = "vkCreateDevice failed";
            return false;
        }
        vkGetDeviceQueue(vk.device, vk.queueFamily, 0, &vk.queue);
    }
    {
        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.queueFamilyIndex = vk.queueFamily;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        if (vkCreateCommandPool(vk.device, &cpci, nullptr, &vk.cmdPool) != VK_SUCCESS) {
            err = "vkCreateCommandPool failed";
            return false;
        }
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = vk.cmdPool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(vk.device, &cbai, &vk.cmd) != VK_SUCCESS) {
            err = "vkAllocateCommandBuffers failed";
            return false;
        }
    }
    // Storage-buffer bindings must stay within maxStorageBufferRange (128 MiB
    // on many mobile GPUs). Use horizontal strips that fit in a 64 MiB per-plane
    // budget and keep 12 float planes (sum/weight/squares + clip means/thresholds
    // + pass-2 sums/weights) within device limits.
    const VkDeviceSize maxRange = std::min<VkDeviceSize>(
        64ull * 1024 * 1024,
        std::max<VkDeviceSize>(4, static_cast<VkDeviceSize>(props.limits.maxStorageBufferRange)));
    const size_t rowsFit = std::max<size_t>(
        1, static_cast<size_t>((maxRange / sizeof(float)) / static_cast<VkDeviceSize>(outW)));
    const int stripRows = static_cast<int>(std::min<size_t>(static_cast<size_t>(outH), rowsFit));
    const size_t stripPixels = static_cast<size_t>(outW) * static_cast<size_t>(stripRows);
    const VkDeviceSize stripBytes = static_cast<VkDeviceSize>(stripPixels) * sizeof(float);
    const int nStrips = (outH + stripRows - 1) / stripRows;
    const int kPlaneBinding[12] = {1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13};
    vk.buffers.reserve(14);
    auto addBuffer = [&](VkDeviceSize bytes, VkStack::Buffer*& slot) -> bool {
        vk.buffers.emplace_back();
        if (!createHostBuffer(vk, bytes, vk.buffers.back(), err)) return false;
        slot = &vk.buffers.back();
        return true;
    };
    if (!addBuffer(static_cast<VkDeviceSize>(maxFrameBytes), vk.frameBuf)) return false;
    if (!addBuffer(sizeof(gpu::StackParamsGpu), vk.paramsBuf)) return false;
    VkStack::Buffer* planeBuf[12]{};
    for (int p = 0; p < 12; ++p) {
        if (!addBuffer(stripBytes, planeBuf[p])) return false;
        if (planeBuf[p] == nullptr) { err = "failed to allocate drizzle plane"; return false; }
    }
    vk.maxFrameBytes = maxFrameBytes;
    vk.canvasPixels = N;
    if (!buildStackPipeline(vk, err)) return false;
    {
        VkDescriptorBufferInfo info[14]{};
        VkBuffer bufs[14]{};
        bufs[0] = vk.frameBuf->buffer;
        bufs[6] = vk.paramsBuf->buffer;
        for (int p = 0; p < 12; ++p) bufs[kPlaneBinding[p]] = planeBuf[p]->buffer;
        VkWriteDescriptorSet writes[14]{};
        for (int i = 0; i < 14; ++i) {
            info[i].buffer = bufs[i];
            info[i].offset = 0;
            info[i].range = VK_WHOLE_SIZE;
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = vk.ds;
            writes[i].dstBinding = static_cast<uint32_t>(i);
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &info[i];
        }
        vkUpdateDescriptorSets(vk.device, 14, writes, 0, nullptr);
    }
    float* planePtr[12]{};
    for (int p = 0; p < 12; ++p) planePtr[p] = static_cast<float*>(planeBuf[p]->mapped);
    const uint32_t gx = static_cast<uint32_t>((outW + gpu::kLocalSizeX - 1) / gpu::kLocalSizeX);
    const auto t0 = std::chrono::steady_clock::now();
    long long hR = 0, hG = 0, hB = 0;
    double wsR = 0.0, wsG = 0.0, wsB = 0.0;
    const int totalOps = nStrips * nFrames * (clip ? 2 : 1);
    int doneOps = 0;
    auto dispatchFrame = [&](int frameIdx, int mode, int y0, int stripH) -> bool {
        gpu::StackParamsGpu p;
        gpu::fillParams(p, outW, outH, frames[frameIdx], cfa, mode, 0, 0.0);
        p.pixfrac = static_cast<float>(std::clamp(params.pixfrac, 0.1, 0.95));
        p.drizzleScale = scale;
        p.rowOffset = y0;
        p.stripRows = stripH;
        p.frameWeight = frames[frameIdx].weight;
        std::memcpy(vk.paramsBuf->mapped, &p, sizeof(p));
        const size_t bytes = static_cast<size_t>(frames[frameIdx].frameWidth) *
                             frames[frameIdx].frameHeight * 2u;
        if (bytes > vk.maxFrameBytes) { err = "frame larger than GPU buffer"; return false; }
        std::memcpy(vk.frameBuf->mapped, maps[frameIdx].data(), bytes);
        if (bytes < vk.maxFrameBytes)
            std::memset(static_cast<unsigned char*>(vk.frameBuf->mapped) + bytes, 0,
                        static_cast<size_t>(vk.maxFrameBytes - bytes));
        vkResetCommandBuffer(vk.cmd, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vkBeginCommandBuffer(vk.cmd, &bi) != VK_SUCCESS) { err = "vkBeginCommandBuffer failed"; return false; }
        vkCmdBindPipeline(vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk.drizzlePipeline);
        vkCmdBindDescriptorSets(vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk.pipeLayout, 0, 1, &vk.ds, 0, nullptr);
        const uint32_t gy = static_cast<uint32_t>((stripH + gpu::kLocalSizeY - 1) / gpu::kLocalSizeY);
        vkCmdDispatch(vk.cmd, gx, gy, 1);
        if (vkEndCommandBuffer(vk.cmd) != VK_SUCCESS) { err = "vkEndCommandBuffer failed"; return false; }
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &vk.cmd;
        if (vkQueueSubmit(vk.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS ||
            vkQueueWaitIdle(vk.queue) != VK_SUCCESS) {
            err = "vkQueueSubmit/Wait failed";
            return false;
        }
        ++doneOps;
        if (progress) {
            DrizzleProgress dp;
            dp.done = doneOps;
            dp.total = totalOps;
            dp.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            progress(dp);
        }
        return true;
    };
    for (int st = 0; st < nStrips; ++st) {
        const int y0 = st * stripRows;
        const int stripH = std::min(stripRows, outH - y0);
        if (params.cancel && params.cancel->load()) { err = "cancelled"; return false; }
        for (int p = 0; p < 12; ++p)
            std::memset(planeBuf[p]->mapped, 0, static_cast<size_t>(stripBytes));
        for (int i = 0; i < nFrames; ++i) {
            if (params.cancel && params.cancel->load()) { err = "cancelled"; return false; }
            if (!dispatchFrame(i, 0, y0, stripH)) return false;
        }
        if (clip) {
            prepareDrizzleClipStrip(static_cast<size_t>(outW) * static_cast<size_t>(stripH),
                                    params.sigmaClip,
                                    planePtr[0], planePtr[1], planePtr[2], planePtr[3],
                                    planePtr[4], planePtr[5], planePtr[6], planePtr[7],
                                    planePtr[8], planePtr[9], planePtr[10], planePtr[11],
                                    hR, hG, hB, wsR, wsG, wsB);
            for (int i = 0; i < nFrames; ++i) {
                if (params.cancel && params.cancel->load()) { err = "cancelled"; return false; }
                if (!dispatchFrame(i, 1, y0, stripH)) return false;
            }
            finalizeDrizzleClipStrip(outW, outH, y0, stripH,
                                     planePtr[0], planePtr[1], planePtr[2], planePtr[3],
                                     planePtr[4], planePtr[5], planePtr[6], planePtr[7],
                                     planePtr[8], planePtr[9], planePtr[10], planePtr[11], out);
        } else {
            normalizeDrizzleStrip(outW, outH, y0, stripH,
                                  planePtr[0], planePtr[1], planePtr[2],
                                  planePtr[3], planePtr[4], planePtr[5],
                                  out, hR, hG, hB, wsR, wsG, wsB);
        }
    }
    finalizeDrizzleOutput(outW, outH, out, hR, hG, hB, wsR, wsG, wsB);
    out.stats.frames = nFrames;
    out.backend = "vulkan-drizzle";
    return true;
}

#else  // !ASTRO_HAVE_VULKAN

bool vulkanBackendProbe(std::string* info) {
    if (info) *info = "Vulkan backend is not compiled in";
    return false;
}

bool stackFramesVulkan(const std::vector<StackFrame>&, int, int, const CfaPattern&, const StackParams&,
                       StackResult&, std::string& err, const std::function<void(const StackProgress&)>&) {
    err = "Vulkan backend is not compiled in";
    return false;
}

bool stackFramesDrizzleVulkan(const std::vector<StackFrame>&, int, int, const CfaPattern&, const DrizzleParams&,
                              DrizzleResult&, std::string& err, const std::function<void(const DrizzleProgress&)>&) {
    err = "Vulkan backend is not compiled in";
    return false;
}

#endif

}  // namespace astro
