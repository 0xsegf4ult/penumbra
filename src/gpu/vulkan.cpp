#include <penumbra/gpu.hpp>
#include <penumbra/shader.hpp>
#include <penumbra/types.hpp>
#include <penumbra/panic.hpp>
#include <penumbra/log.hpp>

#include "vk_util.hpp"
#include "diagnostics.hpp"

#include <volk.h>
#include <vulkan/vk_enum_string_helper.h>
#include <SDL3/SDL_vulkan.h>
#include <SDL3/SDL_error.h>
#include <tracy/Tracy.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstring>
#include <format>
#include <optional>
#include <queue>
#include <span>
#include <vector>

namespace penumbra
{

constexpr static std::array<const char*, 1> default_instance_extensions =
{
	VK_EXT_DEBUG_UTILS_EXTENSION_NAME
};

constexpr static std::array<const char*, 2> default_device_extensions =
{
	VK_KHR_SWAPCHAIN_EXTENSION_NAME,
	VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
};

constexpr static std::array dynamic_states
{
	VK_DYNAMIC_STATE_VIEWPORT,
	VK_DYNAMIC_STATE_SCISSOR,
	VK_DYNAMIC_STATE_CULL_MODE,
	VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
	VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
	VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
	VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT
};

constexpr static size_t max_bindless_textures = 65536;
constexpr static size_t max_bindless_samplers = 32;
constexpr static size_t sem_wait_timeout = 1000000000;
constexpr static size_t max_shader_stages = 2;
constexpr static size_t max_color_attachments = 8;
constexpr static u32 max_timestamps = 256;

struct CB_Signal
{
	GPUSemaphore object{0u};
	u64 value{0};
	GPUStage stage{};
};

struct GPUCommandBufferData
{
	VkCommandBuffer handle;

	GPUPipeline bound_pipe{0u};

	CB_Signal wait_signal{};
	CB_Signal emit_signal{};

	char label[64]{};
};

struct GPUCommandAllocatorData
{
	GPUQueue queue{GPU_QUEUE_INVALID};
	VkCommandPool pool{VK_NULL_HANDLE};
	u32 bump{0u};
	std::vector<GPUCommandBufferData> records;
};

struct QueueData
{
	VkQueue handle;
	VkSemaphore semaphore;
	u64 timeline{0u};

	u32 family;

	bool alias{false};
};

enum ResourceHeapIndex
{
	BINDLESS_SAMPLERS,
	BINDLESS_TEXTURES,
	BINDLESS_RWTEXTURES
};

struct BindlessResourceHeap
{
	u32 top{0u};
	std::vector<u32> freelist;

	u32 allocate()
	{
		if(!freelist.empty())
		{
			u32 handle = freelist.back();
			freelist.pop_back();
			return handle;
		}

		return top++;
	}

	void free(u32 handle)
	{
		if(top == handle + 1)
		{
			top = handle;
			return;
		}

		freelist.push_back(handle);
	}
};

struct GPUBuffer
{
	VkBuffer handle;
	VkDeviceMemory allocation;
	void* mapped;
	size_t size;
	GPUMemoryHeap heap;
};

struct ImageViewInfo
{
	VkImageView handle;
	GPUViewDesc desc;
};

struct GPUTextureData
{
	VkImage handle;
	VkDeviceMemory allocation;
	uvec3 size;
	GPUFormat format;
	std::vector<ImageViewInfo> views;
};

struct GPUPipelineData
{
	VkPipeline handle;
	VkPipelineLayout layout;
	VkDescriptorSetLayout pdsl;
	u32 cbuffer_size;
	u32 pconst_stage;
	u32 pconst_size;
	bool is_compute;
};

struct gpu_context_t
{
	VkInstance instance;
	VkPhysicalDevice phys_device;
	VkDevice device;

	std::array<QueueData, 3> queue_data;
	u32 queue_count{0u};

	std::vector<VkSemaphore> semaphores;
	std::vector<GPUBuffer> buffers;
	std::vector<GPUTextureData> textures;
	std::vector<VkSampler> samplers;
	std::vector<GPUPipelineData> pipelines;

	std::vector<GPUCommandAllocatorData> command_allocators;
	std::vector<u32> free_command_allocators;

	VkDescriptorSetLayout empty_descriptor_layout;	
	VkDescriptorSetLayout bindless_descriptor_layout;
	VkDescriptorPool bindless_descriptor_pool;
	VkDescriptorSet bindless_descriptor_set;

	BindlessResourceHeap bindless_texture_heap;
	BindlessResourceHeap bindless_rwtexture_heap;
	BindlessResourceHeap bindless_sampler_heap;

	GPUTextureDescriptor default_texture_view;
	GPUTextureDescriptor default_rwtexture_view;

	VkSurfaceKHR swapchain_surface;
	VkSwapchainKHR swapchain;
	VkPresentModeKHR swapchain_pmode;

	std::vector<GPUTexture> swapchain_textures;
	u32 current_swapchain_index;
	bool swapchain_dirty;
	u32 acquire_timeouts{0u};

	GPUProperties props;

	VkQueryPool timestamp_pool{VK_NULL_HANDLE};
	u64 timestamp_mask{~0ull};
	float timestamp_period{0.0f};
};

static gpu_context_t* gpu_context = nullptr;

static void copy_debug_string(char* dst, size_t dst_size, std::string_view src)
{
	const size_t len = std::min(src.size(), dst_size - 1);
	std::memcpy(dst, src.data(), len);
	dst[len] = '\0';
}

static void set_object_name(u64 handle, VkObjectType type, std::string_view name)
{
	if(!vkSetDebugUtilsObjectNameEXT || !handle)
		return;

	char buf[128];
	copy_debug_string(buf, sizeof(buf), name);

	const VkDebugUtilsObjectNameInfoEXT name_info
	{
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
		.pNext = nullptr,
		.objectType = type,
		.objectHandle = handle,
		.pObjectName = buf
	};
	vkSetDebugUtilsObjectNameEXT(gpu_context->device, &name_info);
}

static void gpu_check_result(VkResult result, std::string_view func)
{
	if(result == VK_SUCCESS)
		return;

	if(result == VK_ERROR_DEVICE_LOST)
		gpu_diag_report(std::format("{} returned VK_ERROR_DEVICE_LOST", func));

	panic(std::format("gpu: {} failed: {}", func, string_VkResult(result)));
}

static std::vector<VkDeviceQueueCreateInfo> vulkan_device_create_queues()
{
	u32 qf_count{0};
	vkGetPhysicalDeviceQueueFamilyProperties2(gpu_context->phys_device, &qf_count, nullptr);

	std::vector<VkQueueFamilyProperties2> queue_families(qf_count);
	for(auto& qf : queue_families)
	{
		qf.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
		qf.pNext = nullptr;
	}
	
	vkGetPhysicalDeviceQueueFamilyProperties2(gpu_context->phys_device, &qf_count, queue_families.data());

 	auto iter = std::find_if(queue_families.begin(), queue_families.end(),
        [](const VkQueueFamilyProperties2& elem)
        {
                const auto& qfp = elem.queueFamilyProperties;

                return (qfp.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                       (qfp.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
                       (qfp.queueFlags & VK_QUEUE_TRANSFER_BIT);
        });
        gpu_context->queue_data[0].family = std::distance(queue_families.begin(), iter);

        iter = std::find_if(queue_families.begin(), queue_families.end(),
        [](const VkQueueFamilyProperties2& elem)
        {
                const auto& qfp = elem.queueFamilyProperties;

                return !(qfp.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                        (qfp.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
                        (qfp.queueFlags & VK_QUEUE_TRANSFER_BIT);
        });
        gpu_context->queue_data[1].family = (iter != queue_families.end()) ? std::distance(queue_families.begin(), iter) : gpu_context->queue_data[0].family;

        iter = std::find_if(queue_families.begin(), queue_families.end(),
        [](const VkQueueFamilyProperties2& elem)
        {
                const auto& qfp = elem.queueFamilyProperties;

                return !(qfp.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                       !(qfp.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
                        (qfp.queueFlags & VK_QUEUE_TRANSFER_BIT);
        });
        gpu_context->queue_data[2].family = (iter != queue_families.end()) ? std::distance(queue_families.begin(), iter) : gpu_context->queue_data[0].family;

	u32 valid_bits = 64u;
	for(auto& queue : gpu_context->queue_data)
		valid_bits = std::min(valid_bits, queue_families[queue.family].queueFamilyProperties.timestampValidBits);

	gpu_context->timestamp_mask = (valid_bits >= 64u) ? ~0ull : ((1ull << valid_bits) - 1ull);
	if(valid_bits == 0u)
		log::warn("gpu_vulkan: no queue family supports timestamp queries");

	std::vector<VkDeviceQueueCreateInfo> queue_ci;

	float queue_priority = 1.0f;
	u32 prev_family = 0xFFFFFFFF;
	gpu_context->queue_count = 0;
	for(auto& queue : gpu_context->queue_data)
	{
		if(queue.family == prev_family)
			continue;

		prev_family = queue.family;
		queue.alias = false;
		gpu_context->queue_count++;

		VkDeviceQueueCreateInfo ci
		{
			.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.pNext = nullptr,
			.flags = 0,
			.queueFamilyIndex = queue.family,
			.queueCount = 1,
			.pQueuePriorities = &queue_priority
		};

		queue_ci.push_back(ci);
	}

	return queue_ci;
}

static void vulkan_device_setup_queues()
{
	const VkSemaphoreTypeCreateInfo sem_type
	{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
		.pNext = nullptr,
		.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
		.initialValue = 0
	};

	const VkSemaphoreCreateInfo sem_ci
	{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		.pNext = &sem_type
	};

	u32 queue_index = 0;
	for(auto& queue: gpu_context->queue_data)
	{
		vkGetDeviceQueue(gpu_context->device, queue.family, 0, &queue.handle);
		set_object_name(std::bit_cast<u64>(queue.handle), VK_OBJECT_TYPE_QUEUE, gpu_diag_queue_name(GPUQueue(queue_index + 1)));
		queue_index++;

		vkCreateSemaphore(gpu_context->device, &sem_ci, nullptr, &queue.semaphore);
		queue.timeline = 0;
	}
}	

static bool vulkan_create_device(std::span<VkPhysicalDevice> phys_devices, int index = -1)
{
	bool found = false;
	u32 max_score = 0;

	for(int i = 0; i < phys_devices.size(); i++)
	{
		auto phys = phys_devices[i];
		if(index == i)
		{
			found = true;
			gpu_context->phys_device = phys;
			break;
		}

		u32 score = 0;
		VkPhysicalDeviceProperties2 props
		{
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = nullptr
		};

		vkGetPhysicalDeviceProperties2(phys, &props);
		switch(props.properties.deviceType)
		{
		case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
			score += 1000;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
			score += 100;
			break;
		case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
			score += 10;
			break;
		default:
			score += 1;
		}

		if(max_score < score)
		{
			max_score = score;
			found = true;
			gpu_context->phys_device = phys;
		}
	}

	if(!found)
	{
		log::error("gpu_vulkan: no suitable devices found");
		return false;
	}
		
	VkPhysicalDeviceProperties2 props
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
		.pNext = nullptr
	};

	vkGetPhysicalDeviceProperties2(gpu_context->phys_device, &props);

	log::info("gpu_vulkan: selected render device: {}", std::string_view{props.properties.deviceName});
	gpu_context->props.device_name = std::string{props.properties.deviceName};
	gpu_context->timestamp_period = props.properties.limits.timestampPeriod;
	if(gpu_context->timestamp_period <= 0.0f)
		log::warn("gpu_vulkan: device does not support timestamp queries");

	auto queue_ci = vulkan_device_create_queues();

	std::vector<const char*> device_extensions;
	for(auto ext : default_device_extensions)
		device_extensions.push_back(ext);

	u32 dev_ext_count = 0u;
       	vkEnumerateDeviceExtensionProperties(gpu_context->phys_device, nullptr, &dev_ext_count, nullptr);	
	std::vector<VkExtensionProperties> dev_supported_ext(dev_ext_count);
	vkEnumerateDeviceExtensionProperties(gpu_context->phys_device, nullptr, &dev_ext_count, dev_supported_ext.data());

	bool has_ds3 = false;
	bool has_unified_layouts = false;
	bool has_mesh_shader = false;
	for(auto& ext : dev_supported_ext)
	{
		if(!has_ds3 && std::strncmp(ext.extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, VK_MAX_EXTENSION_NAME_SIZE) == 0)
			has_ds3 = true;

		if(!has_unified_layouts && std::strncmp(ext.extensionName, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME, VK_MAX_EXTENSION_NAME_SIZE) == 0)
			has_unified_layouts = true;

		if(!has_mesh_shader && std::strncmp(ext.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME, VK_MAX_EXTENSION_NAME_SIZE) == 0)
			has_mesh_shader = true;
	}

	if(!has_ds3)
	{
		auto msg = std::format("gpu_vulkan: unsupported extension {}", VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
		panic(msg.c_str());
	}

	if(!has_unified_layouts)
		log::warn("gpu_vulkan: {} unsupported: performance might suffer!", VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
	else
		device_extensions.push_back(VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);

	if(has_mesh_shader)
		device_extensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);

	gpu_context->props.mesh_shader_support = has_mesh_shader;

	VkPhysicalDeviceMeshShaderFeaturesEXT msext
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
		.pNext = nullptr,
		.meshShader = true
	};

	VkPhysicalDeviceExtendedDynamicState3FeaturesEXT ds3ext
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT,
		.pNext = has_mesh_shader ? &msext : nullptr,
		.extendedDynamicState3DepthClampEnable = true
	};

	VkPhysicalDeviceRobustness2FeaturesEXT chain_rob2
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
		.pNext = &ds3ext,
		.nullDescriptor = true
	};

	VkPhysicalDeviceVulkan14Features chain_vk14
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
		.pNext = &chain_rob2,
		.indexTypeUint8 = true,
		.maintenance5 = true,
		.pushDescriptor = true
	};

	VkPhysicalDeviceVulkan13Features chain_vk13
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
		.pNext = &chain_vk14,
		.inlineUniformBlock = true,
		.shaderDemoteToHelperInvocation = true,
		.synchronization2 = true,
		.dynamicRendering = true
	};

	VkPhysicalDeviceVulkan12Features chain_vk12
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
		.pNext = &chain_vk13,
		.drawIndirectCount = true,
		.storageBuffer8BitAccess = true,
		.uniformAndStorageBuffer8BitAccess = true, // FIXME: slang bug
		.storagePushConstant8 = true, // FIXME: slang bug
		.shaderInt8 = true,
		.shaderSampledImageArrayNonUniformIndexing = true,
		.shaderStorageImageArrayNonUniformIndexing = true,
		.descriptorBindingSampledImageUpdateAfterBind = true,
		.descriptorBindingStorageImageUpdateAfterBind = true,
		.descriptorBindingUpdateUnusedWhilePending = true,
		.descriptorBindingPartiallyBound = true,
		.descriptorBindingVariableDescriptorCount = true,
		.runtimeDescriptorArray = true,
		.samplerFilterMinmax = true,
		.scalarBlockLayout = true,
		.hostQueryReset = true,
		.timelineSemaphore = true,
		.bufferDeviceAddress = true,
		.vulkanMemoryModel = true,
		.vulkanMemoryModelDeviceScope = true,
		.subgroupBroadcastDynamicId = true
	};

	VkPhysicalDeviceVulkan11Features chain_vk11
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
		.pNext = &chain_vk12,
		.storageBuffer16BitAccess = true,
		.multiview = true,
		.shaderDrawParameters = true
	};

	VkPhysicalDeviceFeatures2 chain_devf2
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		.pNext = &chain_vk11,
		.features =
		{
			.geometryShader = true,
			.logicOp = true,
			.multiDrawIndirect = true,
			.drawIndirectFirstInstance = true,
			.depthClamp = true,
			.fillModeNonSolid = true,
			.samplerAnisotropy = true,
			.textureCompressionBC = true,
			.pipelineStatisticsQuery = true,
			.fragmentStoresAndAtomics = true
		}
	};

	const VkDeviceCreateInfo device_ci
	{
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext = &chain_devf2,
		.queueCreateInfoCount = static_cast<u32>(queue_ci.size()),
		.pQueueCreateInfos = queue_ci.data(),
		.enabledLayerCount = 0,
		.ppEnabledLayerNames = nullptr,
		.enabledExtensionCount = static_cast<u32>(device_extensions.size()),
		.ppEnabledExtensionNames = device_extensions.data(),
		.pEnabledFeatures = nullptr
	};

	std::string ext_msg;
	for(u32 i = 0; i < device_ci.enabledExtensionCount; i++)
		ext_msg += std::format("\n\t{}", device_ci.ppEnabledExtensionNames[i]);

	log::info("gpu_vulkan: device extensions: {}", ext_msg);

	auto status = vkCreateDevice(gpu_context->phys_device, &device_ci, nullptr, &gpu_context->device);
	if(status != VK_SUCCESS)
	{
		log::error("gpu_vulkan: failed to create device: {}", string_VkResult(status));
		return false;
	}

	volkLoadDevice(gpu_context->device);

	vulkan_device_setup_queues();

	return true;
}
	
static bool vulkan_context_init()
{
	if(volkInitialize() != VK_SUCCESS)
	{
		log::error("gpu_vulkan: failed to initialize volk loader");
		return false;
	}

	VkApplicationInfo app_info
	{
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pNext = nullptr,
		.pApplicationName = "penumbra",
		.applicationVersion = 1,
		.pEngineName = "penumbra",
		.engineVersion = 1,
		.apiVersion = VK_API_VERSION_1_4
	};

	std::vector<const char*> instance_extensions;
	for(auto ext : default_instance_extensions)
		instance_extensions.push_back(ext);

	u32 sdl_ext_count = 0;
	auto sdl_ext_array = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
	for(u32 i = 0; i < sdl_ext_count; i++)
		instance_extensions.push_back(sdl_ext_array[i]);

	const VkInstanceCreateInfo instance_info
	{
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.pApplicationInfo = &app_info,
		.enabledLayerCount = 0,
		.ppEnabledLayerNames = nullptr,
		.enabledExtensionCount = static_cast<u32>(instance_extensions.size()),
		.ppEnabledExtensionNames = instance_extensions.data()
	};

	std::string ext_msg;
	for(u32 i = 0; i < instance_info.enabledExtensionCount; i++)
		ext_msg += std::format("\n\t{}", instance_info.ppEnabledExtensionNames[i]);

	log::info("gpu_vulkan: instance extensions: {}", ext_msg);

	if(vkCreateInstance(&instance_info, nullptr, &gpu_context->instance) != VK_SUCCESS)
	{
		log::error("gpu_vulkan: failed to create instance");
		return false;
	}
	volkLoadInstance(gpu_context->instance);

	u32 pdev_count;
	vkEnumeratePhysicalDevices(gpu_context->instance, &pdev_count, nullptr);

	if(!pdev_count)
	{
		log::error("gpu_vulkan: no compatible devices present");
		return false;
	}

	std::vector<VkPhysicalDevice> phys_devices(pdev_count);
	vkEnumeratePhysicalDevices(gpu_context->instance, &pdev_count, phys_devices.data());

	std::string devlist_msg;
	for(u32 i = 0; i < pdev_count; i++)
	{
		VkPhysicalDeviceProperties2 props
		{
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = nullptr
		};

		vkGetPhysicalDeviceProperties2(phys_devices[i], &props);
		devlist_msg += std::format("\n\t{}: {}", i, std::string_view{props.properties.deviceName});
	}
	log::info("gpu_vulkan: enumerated render devices: {}", devlist_msg);

	if(vulkan_create_device(phys_devices))
		return true;

	return false;
}

static void vulkan_setup_descriptor_heaps()
{
	VkDescriptorBindingFlags bflags{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT};

	const auto bindings = std::to_array
	({
		VkDescriptorSetLayoutBinding
		{
			.binding = 0,
			.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
			.descriptorCount = max_bindless_samplers,
			.stageFlags = VK_SHADER_STAGE_ALL,
			.pImmutableSamplers = nullptr
		},
		VkDescriptorSetLayoutBinding
		{
			.binding = 1,
			.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
			.descriptorCount = max_bindless_textures,
			.stageFlags = VK_SHADER_STAGE_ALL,
			.pImmutableSamplers = nullptr
		},
		VkDescriptorSetLayoutBinding
		{
			.binding = 2,
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = max_bindless_textures,
			.stageFlags = VK_SHADER_STAGE_ALL,
			.pImmutableSamplers = nullptr
		}
	});
	
	std::array<VkDescriptorBindingFlags, bindings.size()> flags{bflags};

	VkDescriptorSetLayoutBindingFlagsCreateInfo bflag_ci
	{
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
		.pNext = nullptr,
		.bindingCount = static_cast<u32>(flags.size()),
		.pBindingFlags = flags.data()
	};

	VkDescriptorSetLayoutCreateInfo layout_ci
	{
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.pNext = &bflag_ci,
		.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
		.bindingCount = static_cast<u32>(bindings.size()),
		.pBindings = bindings.data()
	};
	
	vkCreateDescriptorSetLayout(gpu_context->device, &layout_ci, nullptr, &gpu_context->bindless_descriptor_layout);

	auto pool_sizes = std::to_array
	({	
 		VkDescriptorPoolSize
	       	{
			.type = VK_DESCRIPTOR_TYPE_SAMPLER,
			.descriptorCount = max_bindless_samplers
		},	
		VkDescriptorPoolSize
		{
			.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
			.descriptorCount = max_bindless_textures
		},
		VkDescriptorPoolSize
		{
			.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = max_bindless_textures
		}
	});

	VkDescriptorPoolCreateInfo pool_ci
	{
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.pNext = nullptr,
		.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
		.maxSets = 1u,
		.poolSizeCount = static_cast<u32>(pool_sizes.size()),
		.pPoolSizes = pool_sizes.data()
	};
	vkCreateDescriptorPool(gpu_context->device, &pool_ci, nullptr, &gpu_context->bindless_descriptor_pool);

	VkDescriptorSetAllocateInfo alloc_info
	{
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.pNext = nullptr,
		.descriptorPool = gpu_context->bindless_descriptor_pool,
		.descriptorSetCount = 1u,
		.pSetLayouts = &gpu_context->bindless_descriptor_layout
	};

	vkAllocateDescriptorSets(gpu_context->device, &alloc_info, &gpu_context->bindless_descriptor_set);
}

bool gpu_init()
{
	gpu_diagnostics_init();

	gpu_context = new gpu_context_t();

	if(!vulkan_context_init())
		return false;
	
	VkDescriptorSetLayoutCreateInfo layout_ci
	{
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.bindingCount = 0u,
		.pBindings = nullptr
	};
	
	vkCreateDescriptorSetLayout(gpu_context->device, &layout_ci, nullptr, &gpu_context->empty_descriptor_layout);

	vulkan_setup_descriptor_heaps();

	const VkQueryPoolCreateInfo query_ci
	{
		.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.queryType = VK_QUERY_TYPE_TIMESTAMP,
		.queryCount = max_timestamps
	};

	auto query_result = vkCreateQueryPool(gpu_context->device, &query_ci, nullptr, &gpu_context->timestamp_pool);
	gpu_check_result(query_result, "vkCreateQueryPool");
	
	gpu_create_texture
	({
	 	.dim = {1u, 1u, 1u}, 
		.format = GPU_FORMAT_RGBA8_UNORM,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_STORAGE
	});
	set_object_name(std::bit_cast<u64>(gpu_context->textures[0].handle), VK_OBJECT_TYPE_IMAGE, "null_texture");

	gpu_context->default_texture_view = gpu_texture_view_descriptor(GPUTexture{0u}, {.format = GPU_FORMAT_RGBA8_UNORM});
	gpu_context->default_rwtexture_view = gpu_rwtexture_view_descriptor(GPUTexture{0u}, {.format = GPU_FORMAT_RGBA8_UNORM});

	auto internal_alloc = gpu_create_command_allocator(GPU_QUEUE_GRAPHICS);
	auto cmd = gpu_record_commands(internal_alloc);
	gpu_push_label(cmd, "gpu init");
	gpu_texture_layout_transition(cmd, GPUTexture{0u}, GPU_STAGE_NONE, GPU_STAGE_ALL, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);
	gpu_pop_label(cmd);
	auto sync = gpu_submit(GPU_QUEUE_GRAPHICS, cmd);
	gpu_wait_queue(GPU_QUEUE_GRAPHICS, sync);
	gpu_destroy_command_allocator(internal_alloc);

	gpu_create_sampler
	({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_v = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_w = GPU_ADDRESS_MODE_REPEAT
	});

	return true;
}

static void gpu_cleanup_swapchain();

void gpu_shutdown()
{
	gpu_diagnostics_shutdown();

	if(gpu_context->swapchain != VK_NULL_HANDLE)
	{
		gpu_cleanup_swapchain();
		vkDestroySurfaceKHR(gpu_context->instance, gpu_context->swapchain_surface, nullptr);
	}
	
	for(auto res : gpu_context->samplers)
		vkDestroySampler(gpu_context->device, res, nullptr);

	{
		auto& null_tex = gpu_context->textures[0];
		for(auto& view : null_tex.views)
			vkDestroyImageView(gpu_context->device, view.handle, nullptr);

		vkDestroyImage(gpu_context->device, null_tex.handle, nullptr);
		vkFreeMemory(gpu_context->device, null_tex.allocation, nullptr);
	}

	vkDestroyDescriptorPool(gpu_context->device, gpu_context->bindless_descriptor_pool, nullptr);
	vkDestroyDescriptorSetLayout(gpu_context->device, gpu_context->bindless_descriptor_layout, nullptr);

	vkDestroyDescriptorSetLayout(gpu_context->device, gpu_context->empty_descriptor_layout, nullptr);

	vkDestroyQueryPool(gpu_context->device, gpu_context->timestamp_pool, nullptr);

	for(auto& allocator : gpu_context->command_allocators)
	{
		if(allocator.pool)
			vkDestroyCommandPool(gpu_context->device, allocator.pool, nullptr);
	}

	for(auto& queue : gpu_context->queue_data)
	{
		vkDestroySemaphore(gpu_context->device, queue.semaphore, nullptr);
	}

	vkDestroyDevice(gpu_context->device, nullptr);
	vkDestroyInstance(gpu_context->instance, nullptr);

	delete gpu_context;
}

static std::optional<u32> get_memory_type(u32 type, VkMemoryPropertyFlags flags)
{
	VkPhysicalDeviceMemoryProperties2 mp
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
		.pNext = nullptr
	};

	vkGetPhysicalDeviceMemoryProperties2(gpu_context->phys_device, &mp);

	for(u32 i = 0; i < mp.memoryProperties.memoryTypeCount; i++)
	{
		if((type & 1) == 1)
		{
			if((mp.memoryProperties.memoryTypes[i].propertyFlags & flags) == flags)
				return i;
		}
		type >>= 1;
	}

	return std::nullopt;
}

constexpr const char* heap_names[] = 
{
	"GPU_HEAP_HOST",
	"GPU_HEAP_PRIVATE",
	"GPU_HEAP_MAPPED",
	"GPU_HEAP_READBACK"
};

GPUPointer gpu_allocate_memory(size_t size, GPUMemoryHeap heap, GPUBufferUsage usage)
{
	std::array<u32, 3> indices;
	indices[0] = gpu_context->queue_data[0].family;
	indices[1] = gpu_context->queue_data[1].family;
	indices[2] = gpu_context->queue_data[2].family;

	const VkBufferUsageFlags2CreateInfo usage_ci
	{
		.sType = VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO,
		.pNext = nullptr,
		.usage = decode_buffer_usage(usage) | VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT
	};

	const VkBufferCreateInfo buffer_ci
	{
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.pNext = &usage_ci,
		.flags = 0,
		.size = size,
		.usage = 0,
		.sharingMode = gpu_context->queue_count > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
		.queueFamilyIndexCount = gpu_context->queue_count,
		.pQueueFamilyIndices = indices.data()
	};

	VkBuffer buf;
	auto status = vkCreateBuffer(gpu_context->device, &buffer_ci, nullptr, &buf);
	gpu_check_result(status, "vkCreateBuffer");

	VkMemoryRequirements2 mem_req
	{
		.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
		.pNext = nullptr
	};

	const VkBufferMemoryRequirementsInfo2 req_info
	{
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2,
		.pNext = nullptr,
		.buffer = buf
	};

	vkGetBufferMemoryRequirements2(gpu_context->device, &req_info, &mem_req);
	auto mem_idx = get_memory_type(mem_req.memoryRequirements.memoryTypeBits, decode_memory_heap(heap));
	if(!mem_idx.has_value())
	{
		log::error("gpu_vulkan: failed to allocate memory: invalid memory heap");
		return {0, 0};
	}

	const VkMemoryAllocateFlagsInfo alloc_flags
	{
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
		.pNext = nullptr,
		.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT
	};

	const VkMemoryAllocateInfo alloc_chain
	{
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.pNext = &alloc_flags,
		.allocationSize = mem_req.memoryRequirements.size,
		.memoryTypeIndex = mem_idx.value()
	};

	VkDeviceMemory mem;
	status = vkAllocateMemory(gpu_context->device, &alloc_chain, nullptr, &mem);
	gpu_check_result(status, "vkAllocateMemory");

	status = vkBindBufferMemory(gpu_context->device, buf, mem, 0);
	gpu_check_result(status, "vkBindBufferMemory");

	TracyAllocN(mem, size, heap_names[heap]);

	void* ptr = nullptr;
	if(heap != GPU_MEMORY_PRIVATE)
		vkMapMemory(gpu_context->device, mem, 0, size, 0, &ptr);

	gpu_context->buffers.emplace_back(buf, mem, ptr, size, heap);
	auto handle = gpu_context->buffers.size();

	return {handle, 0};
}

void gpu_free_memory(GPUPointer& ptr)
{
	assert(ptr.handle);
	auto& buffer = gpu_context->buffers[ptr.handle - 1];

	TracyFreeN(buffer.allocation, heap_names[buffer.heap]);

	vkDestroyBuffer(gpu_context->device, buffer.handle, nullptr);
	vkFreeMemory(gpu_context->device, buffer.allocation, nullptr);
}

GPUDevicePointer gpu_host_to_device_pointer(const GPUPointer& ptr)
{
	assert(ptr.handle);
	auto& buffer = gpu_context->buffers[ptr.handle - 1];

	const VkBufferDeviceAddressInfo info
	{
		.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
		.pNext = nullptr,
		.buffer = buffer.handle
	};
	
	return vkGetBufferDeviceAddress(gpu_context->device, &info) + ptr.offset;
}

u8* gpu_map_memory(const GPUPointer& ptr)
{
	assert(ptr.handle);
	auto& buffer = gpu_context->buffers[ptr.handle - 1];
	if(!buffer.mapped)
		return nullptr;

	return std::bit_cast<u8*>(buffer.mapped) + ptr.offset;
}

GPUTexture gpu_create_texture(const GPUTextureDesc& desc)
{
	VkImageCreateFlags img_flags{};
	if(desc.type == GPU_TEXTURE_CUBE)
		img_flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	else if(desc.type == GPU_TEXTURE_2D_ARRAY)
		img_flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;	

	VkImage handle;
	const VkImageCreateInfo image_ci
	{
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.pNext = nullptr,
		.flags = img_flags,
		.imageType = image_type_to_vk(desc.type),
		.format = format_to_vk(desc.format),
		.extent = {desc.dim.x, desc.dim.y, desc.dim.z},
		.mipLevels = desc.mip_count,
		.arrayLayers = desc.layer_count,
		.samples = sample_count_to_vk(desc.sample_count),
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = image_usage_to_vk(desc.usage),
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
	};
	
	const VkPhysicalDeviceImageFormatInfo2 format_info
	{
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
		.pNext = nullptr,
		.format = image_ci.format,
		.type = image_ci.imageType,
		.tiling = image_ci.tiling,
		.usage = image_ci.usage,
		.flags = image_ci.flags
	};

	VkImageFormatProperties2 format_props
	{
		.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
		.pNext = nullptr
	};

	auto status = vkGetPhysicalDeviceImageFormatProperties2(gpu_context->phys_device, &format_info, &format_props);
	gpu_check_result(status, "vkGetPhysicalDeviceImageFormatProperties2");

	status = vkCreateImage(gpu_context->device, &image_ci, nullptr, &handle);
	gpu_check_result(status, "vkCreateImage");

	VkMemoryRequirements mem_req{};
	vkGetImageMemoryRequirements(gpu_context->device, handle, &mem_req);
	auto mem_type = get_memory_type(mem_req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if(!mem_type.has_value())
	{
		log::error("gpu_vulkan: failed to allocate texture memory: invalid memory heap");
		return GPUTexture{0u};
	}

	VkDeviceMemory memory;
	const VkMemoryAllocateInfo alloc
	{
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.pNext = nullptr,
		.allocationSize = mem_req.size,
		.memoryTypeIndex = mem_type.value()
	};

	status = vkAllocateMemory(gpu_context->device, &alloc, nullptr, &memory);
	gpu_check_result(status, "vkAllocateMemory");

	TracyAllocN(memory, alloc.allocationSize, heap_names[GPU_MEMORY_PRIVATE]);

	status = vkBindImageMemory(gpu_context->device, handle, memory, 0);
	gpu_check_result(status, "vkBindImageMemory");

	gpu_context->textures.push_back(GPUTextureData{handle, memory, desc.dim, desc.format});
	return GPUTexture{static_cast<u32>(gpu_context->textures.size() - 1)};
}

void gpu_destroy_texture(GPUTexture tex)
{
	assert(tex && "cannot destroy default texture");
	auto& tex_info = gpu_context->textures[tex];

	for(auto& view : tex_info.views)
		vkDestroyImageView(gpu_context->device, view.handle, nullptr);

	TracyFreeN(tex_info.allocation, heap_names[GPU_MEMORY_PRIVATE]);

	vkDestroyImage(gpu_context->device, tex_info.handle, nullptr);
	vkFreeMemory(gpu_context->device, tex_info.allocation, nullptr);
}

static VkImageView get_or_create_image_view(GPUTextureData& tex, const GPUViewDesc& desc)
{
	auto view_desc_equal = [](const GPUViewDesc& lhs, const GPUViewDesc& rhs) -> bool
	{
		return (std::memcmp(&lhs, &rhs, sizeof(GPUViewDesc)) == 0);
	};

	for(auto& view : tex.views)
		if(view_desc_equal(view.desc, desc))
			return view.handle;

	const VkImageViewCreateInfo view_ci
	{
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.image = tex.handle,
		.viewType = image_view_type_to_vk(desc.type),
		.format = format_to_vk(desc.format),
		.components = 
		{
			VK_COMPONENT_SWIZZLE_IDENTITY, 
			VK_COMPONENT_SWIZZLE_IDENTITY, 
			VK_COMPONENT_SWIZZLE_IDENTITY, 
			VK_COMPONENT_SWIZZLE_IDENTITY
		},
		.subresourceRange =
		{
			.aspectMask = format_to_vk_aspect(desc.format),
			.baseMipLevel = desc.base_mip,
			.levelCount = desc.mip_count == GPU_ALL_MIPS ? VK_REMAINING_MIP_LEVELS : desc.mip_count,
		       	.baseArrayLayer = desc.base_layer,
			.layerCount = desc.layer_count == GPU_ALL_LAYERS ? VK_REMAINING_ARRAY_LAYERS : desc.layer_count	
		}	
	};

	VkImageView view;
	auto result = vkCreateImageView(gpu_context->device, &view_ci, nullptr, &view);
	gpu_check_result(result, "vkCreateImageView");

	tex.views.push_back({view, desc});

	return view;
}

GPUTextureDescriptor gpu_texture_view_descriptor(GPUTexture tex, const GPUViewDesc& desc)
{
	auto view = get_or_create_image_view(gpu_context->textures[tex], desc);
	if(view == VK_NULL_HANDLE)
		return {0, 0, desc};

	const VkDescriptorImageInfo img_info
	{
		.sampler = VK_NULL_HANDLE,
		.imageView = view,
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL
	};

	const VkWriteDescriptorSet ds_write
	{
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.pNext = nullptr,
		.dstSet = gpu_context->bindless_descriptor_set,
		.dstBinding = 1,
		.dstArrayElement = gpu_context->bindless_texture_heap.allocate(),
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
		.pImageInfo = &img_info,
		.pBufferInfo = nullptr,
		.pTexelBufferView = nullptr
	};

	vkUpdateDescriptorSets(gpu_context->device, 1u, &ds_write, 0u, nullptr);	
	return GPUTextureDescriptor{ds_write.dstArrayElement, 0, desc};
}

GPUTextureDescriptor gpu_rwtexture_view_descriptor(GPUTexture tex, const GPUViewDesc& desc)
{
	auto view = get_or_create_image_view(gpu_context->textures[tex], desc);
	if(view == VK_NULL_HANDLE)
		return {0, 0, desc};

	const VkDescriptorImageInfo img_info
	{
		.sampler = VK_NULL_HANDLE,
		.imageView = view,
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL
	};

	const VkWriteDescriptorSet ds_write
	{
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.pNext = nullptr,
		.dstSet = gpu_context->bindless_descriptor_set,
		.dstBinding = 2,
		.dstArrayElement = gpu_context->bindless_rwtexture_heap.allocate(),
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
		.pImageInfo = &img_info,
		.pBufferInfo = nullptr,
		.pTexelBufferView = nullptr
	};

	vkUpdateDescriptorSets(gpu_context->device, 1u, &ds_write, 0u, nullptr);
	return GPUTextureDescriptor{ds_write.dstArrayElement, GPU_TEXTURE_DESCRIPTOR_RW, desc};
}

GPUSampler gpu_create_sampler(const GPUSamplerDesc& desc)
{
	const VkSamplerCreateInfo sampler_ci
	{
		.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.magFilter = filter_to_vk(desc.mag_filter),
		.minFilter = filter_to_vk(desc.min_filter),
		.mipmapMode = filter_to_mipmap_vk(desc.mip_filter),
		.addressModeU = address_mode_to_vk(desc.address_mode_u),
		.addressModeV = address_mode_to_vk(desc.address_mode_v),
		.addressModeW = address_mode_to_vk(desc.address_mode_w),
		.mipLodBias = 0.0f,
		.anisotropyEnable = (desc.max_anisotropy == 0.0f) ? false : true,
		.maxAnisotropy = desc.max_anisotropy,
		.compareEnable = (desc.compare_op != GPU_COMPARE_OP_NONE),
		.compareOp = compare_op_to_vk(desc.compare_op),
		.minLod = 0.0f,
		.maxLod = VK_LOD_CLAMP_NONE,
		.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
		.unnormalizedCoordinates = false
	};


	VkSampler sampler;
	auto result = vkCreateSampler(gpu_context->device, &sampler_ci, nullptr, &sampler);
	gpu_check_result(result, "vkCreateSampler");

	const VkDescriptorImageInfo info
	{
		.sampler = sampler,
		.imageView = VK_NULL_HANDLE
	};

	const VkWriteDescriptorSet ds_write
	{
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.pNext = nullptr,	
		.dstSet = gpu_context->bindless_descriptor_set,
		.dstBinding = 0,
		.dstArrayElement = gpu_context->bindless_sampler_heap.allocate(),
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
		.pImageInfo = &info,
		.pBufferInfo = nullptr,
		.pTexelBufferView = nullptr
	};	
	vkUpdateDescriptorSets(gpu_context->device, 1u, &ds_write, 0u, nullptr);	
	
	gpu_context->samplers.push_back(sampler);
	return GPUSampler{ds_write.dstArrayElement};
}

void gpu_free_descriptor(GPUTextureDescriptor descriptor)
{
	bool is_rw = descriptor.flags & GPU_TEXTURE_DESCRIPTOR_RW;
	BindlessResourceHeap& heap = is_rw ? gpu_context->bindless_rwtexture_heap : gpu_context->bindless_texture_heap;
	heap.free(descriptor.handle);	
}	

static GPUCommandAllocatorData& allocator_data(GPUCommandAllocator alloc)
{
	assert(alloc);
	assert(alloc <= gpu_context->command_allocators.size());

	auto& data = gpu_context->command_allocators[alloc - 1];
	assert(data.pool && "command allocator destroyed");
	return data;
}

static GPUCommandBufferData& cmd_data(GPUCommandBuffer cmd)
{
	auto& allocator = allocator_data(cmd >> 16);

	const u32 offset = cmd & 0xFFFFu;
	assert(offset < allocator.records.size());
	return allocator.records[offset];
}

GPUCommandAllocator gpu_create_command_allocator(GPUQueue queue)
{
	assert(queue > GPU_QUEUE_INVALID);

	u32 index;
	if(!gpu_context->free_command_allocators.empty())
	{
		index = gpu_context->free_command_allocators.back();
		gpu_context->free_command_allocators.pop_back();
	}
	else
	{
		assert(gpu_context->command_allocators.size() < 0x10000u && "command allocator limit reached");
		index = static_cast<u32>(gpu_context->command_allocators.size());
		gpu_context->command_allocators.emplace_back();
	}

	auto& allocator = gpu_context->command_allocators[index];

	const VkCommandPoolCreateInfo pool_ci
	{
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.pNext = nullptr,
		.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
		.queueFamilyIndex = gpu_context->queue_data[queue - 1].family
	};

	auto result = vkCreateCommandPool(gpu_context->device, &pool_ci, nullptr, &allocator.pool);
	gpu_check_result(result, "vkCreateCommandPool");

	allocator.queue = queue;
	allocator.bump = 0u;
	allocator.records.clear();

	return static_cast<GPUCommandAllocator>(index + 1);
}

void gpu_destroy_command_allocator(GPUCommandAllocator alloc)
{
	if(!alloc || alloc > gpu_context->command_allocators.size())
		return;

	auto& allocator = gpu_context->command_allocators[alloc - 1];
	if(!allocator.pool)
		return;

	vkDestroyCommandPool(gpu_context->device, allocator.pool, nullptr);
	allocator = {};
	gpu_context->free_command_allocators.push_back(alloc - 1);
}

void gpu_reset_command_allocator(GPUCommandAllocator alloc)
{
	auto& allocator = allocator_data(alloc);

	auto result = vkResetCommandPool(gpu_context->device, allocator.pool, 0);
	gpu_check_result(result, "vkResetCommandPool");

	allocator.bump = 0u;
}

GPUCommandBuffer gpu_record_commands(GPUCommandAllocator alloc)
{
	ZoneScoped;
	gpu_diag_check_stalls();

	auto& allocator = allocator_data(alloc);
	assert(allocator.bump <= 0xFFFFu && "command allocator offset overflow");

	const VkCommandBufferBeginInfo begin_info
	{
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.pNext = nullptr,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		.pInheritanceInfo = nullptr
	};

	if(allocator.bump == allocator.records.size())
	{
		const VkCommandBufferAllocateInfo alloc_info
		{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.pNext = nullptr,
			.commandPool = allocator.pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
			.commandBufferCount = 1
		};

		VkCommandBuffer cbuf;
		auto result = vkAllocateCommandBuffers(gpu_context->device, &alloc_info, &cbuf);
		gpu_check_result(result, "vkAllocateCommandBuffers");

		allocator.records.push_back({cbuf});
	}

	auto& record = allocator.records[allocator.bump];
	record = {record.handle};

	auto result = vkBeginCommandBuffer(record.handle, &begin_info);
	gpu_check_result(result, "vkBeginCommandBuffer");

	const GPUCommandBuffer cmd = (alloc << 16) | allocator.bump;
	allocator.bump++;
	return cmd;
}

u64 gpu_submit(GPUQueue queue, GPUCommandBuffer cmd)
{
	ZoneScoped;
	assert(queue > GPU_QUEUE_INVALID);
	gpu_diag_check_stalls();

	auto& record = cmd_data(cmd);
	auto& allocator = allocator_data(cmd >> 16);
	assert(allocator.queue == queue && "command buffer was recorded on a different queue");

	VkCommandBuffer cbuf = record.handle;
	vkEndCommandBuffer(cbuf);

	auto& qd = gpu_context->queue_data[queue - 1];
	++qd.timeline;

	std::array<VkSemaphoreSubmitInfo, 2> wait_signals;
	std::array<VkSemaphoreSubmitInfo, 2> emit_signals;
	u32 ws_count = 0u;
	u32 es_count = 1u;

	emit_signals[0] = 
	{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		.pNext = nullptr,
		.semaphore = qd.semaphore,
		.value = qd.timeline,
		.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
		.deviceIndex = 0
	};

	if(record.wait_signal.object)
	{
		assert(ws_count < 2 && "This command buffer is waiting on too many signals");
		wait_signals[ws_count++] =
		{
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
			.pNext = nullptr,
			.semaphore = gpu_context->semaphores[record.wait_signal.object - 1],
			.value = record.wait_signal.value,
			.stageMask = gpu_stage_to_vk(record.wait_signal.stage),
			.deviceIndex = 0
		};
	}

	if(record.emit_signal.object)
	{
		assert(es_count < 2 && "This command buffer is emitting too many signals");
		emit_signals[es_count++] =
		{
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
			.pNext = nullptr,
			.semaphore = gpu_context->semaphores[record.emit_signal.object - 1],
			.value = record.emit_signal.value,
			.stageMask = gpu_stage_to_vk(record.emit_signal.stage),
			.deviceIndex = 0
		};
	}

	const VkCommandBufferSubmitInfo cmd_sub
	{
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
		.pNext = nullptr,
		.commandBuffer = cbuf,
		.deviceMask = 0
	};

	const VkSubmitInfo2 batch
	{
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
		.pNext = nullptr,
		.flags = 0,
		.waitSemaphoreInfoCount = ws_count,
		.pWaitSemaphoreInfos = ws_count > 0 ? wait_signals.data() : nullptr,
		.commandBufferInfoCount = 1u,
		.pCommandBufferInfos = &cmd_sub,
		.signalSemaphoreInfoCount = es_count,
		.pSignalSemaphoreInfos = emit_signals.data()
	};

	auto result = vkQueueSubmit2(qd.handle, 1u, &batch, nullptr);
	gpu_check_result(result, "vkQueueSubmit2");

	gpu_diag_record_submit(queue, qd.timeline, record.label);
	return qd.timeline;
}

void gpu_wait_queue(GPUQueue queue, u64 timeline)
{
	ZoneScoped;
	assert(queue > GPU_QUEUE_INVALID);

	const VkSemaphoreWaitInfo wait
	{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
		.pNext = nullptr,
		.flags = 0,
		.semaphoreCount = 1u,
		.pSemaphores = &gpu_context->queue_data[queue - 1].semaphore,
		.pValues = &timeline
	};

	auto result = vkWaitSemaphores(gpu_context->device, &wait, sem_wait_timeout);
	if(result == VK_TIMEOUT)
	{
		u64 g_val = 0;
		gpu_diag_queue_watermark(queue, g_val);
		gpu_diag_report(std::format("{} queue wait timed out: timeline {:#x} not reached (queue completed {:#x})",
			gpu_diag_queue_name(queue), timeline, g_val));
	}

	gpu_check_result(result, "vkWaitSemaphores");
}

bool gpu_diag_queue_watermark(GPUQueue queue, u64& out)
{
	if(!gpu_context || !gpu_context->device || queue <= GPU_QUEUE_INVALID || queue > GPU_QUEUE_TRANSFER)
		return false;

	auto result = vkGetSemaphoreCounterValue(gpu_context->device, gpu_context->queue_data[queue - 1].semaphore, &out);
	return result == VK_SUCCESS;
}

void gpu_wait_idle()
{
	ZoneScoped;
	auto result = vkDeviceWaitIdle(gpu_context->device);
	gpu_check_result(result, "vkDeviceWaitIdle");
}

void gpu_push_label(GPUCommandBuffer cmd, std::string_view name)
{
	auto& record = cmd_data(cmd);

	if(!record.label[0])
		copy_debug_string(record.label, sizeof(record.label), name);

	if(!vkCmdBeginDebugUtilsLabelEXT)
		return;

	char buf[128];
	copy_debug_string(buf, sizeof(buf), name);

	const VkDebugUtilsLabelEXT label
	{
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
		.pNext = nullptr,
		.pLabelName = buf,
		.color = {0.2f, 0.6f, 1.0f, 1.0f}
	};
	vkCmdBeginDebugUtilsLabelEXT(record.handle, &label);
}

void gpu_pop_label(GPUCommandBuffer cmd)
{
	if(!vkCmdEndDebugUtilsLabelEXT)
		return;

	vkCmdEndDebugUtilsLabelEXT(cmd_data(cmd).handle);
}

void gpu_insert_label(GPUCommandBuffer cmd, std::string_view name)
{
	if(!vkCmdInsertDebugUtilsLabelEXT)
		return;

	char buf[128];
	copy_debug_string(buf, sizeof(buf), name);

	const VkDebugUtilsLabelEXT label
	{
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
		.pNext = nullptr,
		.pLabelName = buf,
		.color = {0.2f, 0.6f, 1.0f, 1.0f}
	};
	vkCmdInsertDebugUtilsLabelEXT(cmd_data(cmd).handle, &label);
}

void gpu_set_texture_debug_name(GPUTexture tex, std::string_view name)
{
	assert(tex < gpu_context->textures.size());
	set_object_name(std::bit_cast<u64>(gpu_context->textures[tex].handle), VK_OBJECT_TYPE_IMAGE, name);
}

void gpu_set_pipeline_debug_name(GPUPipeline pipe, std::string_view name)
{
	assert(pipe);
	assert(pipe <= gpu_context->pipelines.size());
	set_object_name(std::bit_cast<u64>(gpu_context->pipelines[pipe - 1].handle), VK_OBJECT_TYPE_PIPELINE, name);
}

void gpu_set_semaphore_debug_name(GPUSemaphore sem, std::string_view name)
{
	assert(sem);
	set_object_name(std::bit_cast<u64>(gpu_context->semaphores[sem - 1]), VK_OBJECT_TYPE_SEMAPHORE, name);
}

void gpu_set_queue_debug_name(GPUQueue queue, std::string_view name)
{
	assert(queue > GPU_QUEUE_INVALID);
	set_object_name(std::bit_cast<u64>(gpu_context->queue_data[queue - 1].handle), VK_OBJECT_TYPE_QUEUE, name);
}

GPUSemaphore gpu_create_semaphore(u64 initial_value, GPUSemaphoreType type)
{
	const VkSemaphoreTypeCreateInfo sem_type
	{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
		.pNext = nullptr,
		.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
		.initialValue = initial_value
	};

	VkSemaphoreCreateInfo sem_ci
	{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		.pNext = &sem_type
	};

	if(type == GPU_SEMAPHORE_BINARY)
		sem_ci.pNext = nullptr;

	VkSemaphore sem;
	auto result = vkCreateSemaphore(gpu_context->device, &sem_ci, nullptr, &sem);
	gpu_check_result(result, "vkCreateSemaphore");

	gpu_context->semaphores.push_back(sem);
	return GPUSemaphore{static_cast<u32>(gpu_context->semaphores.size())};
}

void gpu_destroy_semaphore(GPUSemaphore sem)
{
	assert(sem);
	vkDestroySemaphore(gpu_context->device, gpu_context->semaphores[sem - 1], nullptr);
}

u64 gpu_semaphore_read_counter(GPUSemaphore sem)
{
	assert(sem);
	
	u64 val = 0;
	auto result = vkGetSemaphoreCounterValue(gpu_context->device, gpu_context->semaphores[sem - 1], &val);
	gpu_check_result(result, "vkGetSemaphoreCounterValue");

	return val;
}

static VkDescriptorSetLayout shader_create_push_descriptor_set(const ShaderIR::CBufferInfo& info)
{
	const VkDescriptorSetLayoutBinding binding
	{
		.binding = 0,
		.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		.descriptorCount = 1u,
		.stageFlags = shader_stage_to_vk_flags(GPUStage{info.stage_flags}),
		.pImmutableSamplers = nullptr
	};

	const VkDescriptorSetLayoutCreateInfo dsl_ci
	{
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.pNext = nullptr,
		.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT,
		.bindingCount = 1u,
		.pBindings = &binding
	};

	VkDescriptorSetLayout dsl;
	auto result = vkCreateDescriptorSetLayout(gpu_context->device, &dsl_ci, nullptr, &dsl);
	gpu_check_result(result, "vkCreateDescriptorSetLayout");

	return dsl;
}

static std::pair<VkPipelineLayout, u64> shader_create_pipeline_layout(const ShaderIR& shader)
{	
	std::array<VkDescriptorSetLayout, 2> ds_layouts;

	u64 pdsl_handle = 0;
	if(shader.cbuffer.size)
	{
		ds_layouts[0] = shader_create_push_descriptor_set(shader.cbuffer);
		pdsl_handle = std::bit_cast<u64>(ds_layouts[0]);
	}
	else
	{
		ds_layouts[0] = gpu_context->empty_descriptor_layout;
	}

	ds_layouts[1] = gpu_context->bindless_descriptor_layout;

	const VkPushConstantRange s_pconst
	{
		.stageFlags = shader_stage_to_vk_flags(GPUStage{shader.pconst.stage_flags}),
		.offset = 0,
		.size = shader.pconst.size
	};

	const VkPipelineLayoutCreateInfo layout_ci
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.setLayoutCount = 2u,
		.pSetLayouts = ds_layouts.data(),
		.pushConstantRangeCount = shader.pconst.size ? 1u : 0u,
		.pPushConstantRanges = shader.pconst.size ? &s_pconst : nullptr
	};

	VkPipelineLayout layout;
	auto result = vkCreatePipelineLayout(gpu_context->device, &layout_ci, nullptr, &layout);
	gpu_check_result(result, "vkCreatePipelineLayout");

	return {layout, pdsl_handle};
}

static GPUPipeline alloc_pipeline(const GPUPipelineData& data)
{
	gpu_context->pipelines.push_back(data);
	return GPUPipeline{static_cast<u32>(gpu_context->pipelines.size())};
}

GPUPipeline gpu_create_compute_pipeline(const ShaderIR& shader)
{
	auto [layout, pdsl_handle] = shader_create_pipeline_layout(shader);

	const VkShaderModuleCreateInfo sm_info
	{
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.codeSize = shader.stages[0].spirv.size() * sizeof(u32),
		.pCode = shader.stages[0].spirv.data()
	};

	const VkComputePipelineCreateInfo pipeline_ci
	{
		.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.stage = 
		{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.pNext = &sm_info,
			.flags = 0,
			.stage = VK_SHADER_STAGE_COMPUTE_BIT,
			.module = nullptr,
			.pName = "main",
			.pSpecializationInfo = nullptr
		},
		.layout = layout,
		.basePipelineHandle = VK_NULL_HANDLE,
		.basePipelineIndex = 0
	};

	VkPipeline pipe;
	auto result = vkCreateComputePipelines(gpu_context->device, nullptr, 1u, &pipeline_ci, nullptr, &pipe);
	gpu_check_result(result, "vkCreateComputePipelines");

	return alloc_pipeline
	({
		pipe,
		layout,
		std::bit_cast<VkDescriptorSetLayout>(pdsl_handle),
		static_cast<u32>(shader.cbuffer.size),
		static_cast<u32>(shader_stage_to_vk_flags(GPUStage{shader.pconst.stage_flags})),
		static_cast<u32>(shader.pconst.size),
		true
	});
}

static GPUPipeline internal_create_graphics_pipeline(const ShaderIR& shader, const GPURasterDesc& raster, bool is_mesh)
{
	auto [layout, pdsl_handle] = shader_create_pipeline_layout(shader);
	std::array<VkShaderModuleCreateInfo, max_shader_stages> sm_info;
	std::array<VkPipelineShaderStageCreateInfo, max_shader_stages> stages;
	
	u32 num_stages = 0;
	for(auto& stage : shader.stages)
	{
		if(stage.spirv.empty())
			break;

		sm_info[num_stages] =
		{
			.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
			.pNext = nullptr,
			.flags = 0,
			.codeSize = stage.spirv.size() * sizeof(u32),
			.pCode = stage.spirv.data()
		};

		stages[num_stages] = 
		{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.pNext = &sm_info[num_stages],
			.flags = 0,
			.stage = shader_stage_to_vk(GPUStage{stage.pipeline_stage}),
			.module = VK_NULL_HANDLE,
			.pName = "main",
			.pSpecializationInfo = nullptr
		};
		num_stages++;
	}

	const VkPipelineVertexInputStateCreateInfo vtxinput
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.vertexBindingDescriptionCount = 0,
		.vertexAttributeDescriptionCount = 0
	};

	const VkPipelineInputAssemblyStateCreateInfo inputasm
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.topology = raster_topology_to_vk(raster.topology),
		.primitiveRestartEnable = false
	};

	const VkPipelineDynamicStateCreateInfo dyn_st
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.dynamicStateCount = static_cast<u32>(dynamic_states.size()),
		.pDynamicStates = dynamic_states.data()
	};

	const VkPipelineTessellationStateCreateInfo tess_state
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.patchControlPoints = 1
	};

	const VkPipelineViewportStateCreateInfo viewport
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.viewportCount = 1,
		.scissorCount = 1
	};

	const VkPipelineRasterizationStateCreateInfo raster_state
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.rasterizerDiscardEnable = false,
		.polygonMode = raster_polymode_to_vk(raster.polymode),
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
		.depthBiasEnable = false,
		.lineWidth = 1.0f
	};

	const VkPipelineMultisampleStateCreateInfo multisample
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
		.sampleShadingEnable = false,
		.alphaToCoverageEnable = false,
		.alphaToOneEnable = false
	};

	const VkPipelineDepthStencilStateCreateInfo depthstencil
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.depthBoundsTestEnable = false,
		.stencilTestEnable = false
	};

	std::array<VkPipelineColorBlendAttachmentState, max_color_attachments> blend_att;
	for(u32 i = 0; i < raster.color_targets.size(); i++)
	{
		auto& att = blend_att[i];
		if(raster.blendstate == nullptr)
		{
			att.blendEnable = false;
			att.colorWriteMask = 0xf;
			continue;
		}

		att.blendEnable = true;
		att.srcColorBlendFactor = blend_factor_to_vk(raster.blendstate->src_color_factor);
		att.dstColorBlendFactor = blend_factor_to_vk(raster.blendstate->dst_color_factor);
		att.colorBlendOp = blend_op_to_vk(raster.blendstate->color_op);
		att.srcAlphaBlendFactor = blend_factor_to_vk(raster.blendstate->src_alpha_factor);
		att.dstAlphaBlendFactor = blend_factor_to_vk(raster.blendstate->dst_alpha_factor);
		att.alphaBlendOp = blend_op_to_vk(raster.blendstate->alpha_op);
		att.colorWriteMask = raster.blendstate->color_write_mask;	
	}
	
	const VkPipelineColorBlendStateCreateInfo blend
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.logicOpEnable = false,
		.attachmentCount = static_cast<u32>(raster.color_targets.size()),
		.pAttachments = blend_att.data()
	};

	std::array<VkFormat, max_color_attachments> color_formats;
	u32 num_color_formats = 0;
	for(auto fmt : raster.color_targets)
		color_formats[num_color_formats++] = format_to_vk(fmt);

	const VkPipelineRenderingCreateInfo dynamic_rendering
	{
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
		.pNext = nullptr,
		.viewMask = 0,
		.colorAttachmentCount = num_color_formats,
		.pColorAttachmentFormats = color_formats.data(), 
		.depthAttachmentFormat = format_to_vk(raster.depth_format),
		.stencilAttachmentFormat = VK_FORMAT_UNDEFINED
	};

	const VkGraphicsPipelineCreateInfo pipeline_ci
	{
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.pNext = &dynamic_rendering,
		.flags = 0,
		.stageCount = num_stages,
		.pStages = stages.data(),
		.pVertexInputState = is_mesh ? nullptr : &vtxinput,
		.pInputAssemblyState = is_mesh ? nullptr : &inputasm,
		.pTessellationState = is_mesh ? nullptr : &tess_state,
		.pViewportState = &viewport,
		.pRasterizationState = &raster_state,
		.pMultisampleState = &multisample,
		.pDepthStencilState = &depthstencil,
		.pColorBlendState = &blend,
		.pDynamicState = &dyn_st,
		.layout = layout,
		.renderPass = VK_NULL_HANDLE,
		.subpass = 0,
		.basePipelineHandle = VK_NULL_HANDLE,
		.basePipelineIndex = 0
	};

	VkPipeline pipe;
	auto result = vkCreateGraphicsPipelines(gpu_context->device, nullptr, 1u, &pipeline_ci, nullptr, &pipe);
	gpu_check_result(result, "vkCreateGraphicsPipelines");

	return alloc_pipeline
	({
		pipe,
		layout,
		std::bit_cast<VkDescriptorSetLayout>(pdsl_handle),
		static_cast<u32>(shader.cbuffer.size),
		static_cast<u32>(shader_stage_to_vk_flags(GPUStage{shader.pconst.stage_flags})),
		static_cast<u32>(shader.pconst.size),
		false
	});
}

void gpu_destroy_pipeline(GPUPipeline pipe)
{
	if(!pipe || pipe > gpu_context->pipelines.size())
		return;

	auto& data = gpu_context->pipelines[pipe - 1];
	if(!data.handle)
		return;

	vkDestroyPipeline(gpu_context->device, data.handle, nullptr);
	vkDestroyPipelineLayout(gpu_context->device, data.layout, nullptr);

	if(data.pdsl)
		vkDestroyDescriptorSetLayout(gpu_context->device, data.pdsl, nullptr);

	data = {};
}

void gpu_mem_copy(GPUCommandBuffer cmd, const GPUPointer& src, const GPUPointer& dst, size_t size)
{
	assert(src.handle);
	assert(dst.handle);
	auto& src_buffer = gpu_context->buffers[src.handle - 1];
	auto& dst_buffer = gpu_context->buffers[dst.handle - 1];
	assert(src.offset + size <= src_buffer.size);
	assert(dst.offset + size <= dst_buffer.size);

	const VkBufferCopy region
	{
		.srcOffset = src.offset,
		.dstOffset = dst.offset,
		.size = size
	};

	vkCmdCopyBuffer(cmd_data(cmd).handle, src_buffer.handle, dst_buffer.handle, 1, &region);
}

GPUPipeline gpu_create_graphics_pipeline(const ShaderIR& shader, const GPURasterDesc& raster)
{
	return internal_create_graphics_pipeline(shader, raster, false);
}

GPUPipeline gpu_create_mesh_pipeline(const ShaderIR& shader, const GPURasterDesc& raster)
{
	return internal_create_graphics_pipeline(shader, raster, true);
}

void gpu_mem_clear(GPUCommandBuffer cmd, const GPUPointer& dst, size_t size)
{
	assert(dst.handle);
	auto& dst_buffer = gpu_context->buffers[dst.handle - 1];
	assert(dst.offset + size <= dst_buffer.size);
	
	vkCmdFillBuffer(cmd_data(cmd).handle, dst_buffer.handle, dst.offset, size, 0);
}

void gpu_copy_to_texture(GPUCommandBuffer cmd, const GPUPointer& src, GPUTexture dst, u32 mips, u32 layers)
{
	assert(src.handle);
	auto& buffer = gpu_context->buffers[src.handle - 1];
	assert(src.offset < buffer.size);
	auto& texture = gpu_context->textures[dst];

	VkBufferImageCopy region
	{
		.bufferOffset = src.offset,
		.imageSubresource =
		{
			.aspectMask = format_to_vk_aspect(texture.format),
			.mipLevel = 0,
			.baseArrayLayer = 0,
			.layerCount = layers
		},
		.imageOffset = {0, 0, 0},
		.imageExtent = {texture.size.x, texture.size.y, texture.size.z}
	};

	for(u32 i = 0; i < mips; i++)
	{
		if(i > 0)
		{
			region.bufferOffset += gpu_format_size(texture.format, region.imageExtent.width, region.imageExtent.height, region.imageExtent.depth) * layers;
			region.imageSubresource.mipLevel = i;
			region.imageExtent.width = region.imageExtent.width > 1 ? region.imageExtent.width / 2 : 1u;
			region.imageExtent.height = region.imageExtent.height > 1 ? region.imageExtent.height / 2 : 1u;
			region.imageExtent.depth = region.imageExtent.depth > 1 ? region.imageExtent.depth / 2 : 1u;
		}

		vkCmdCopyBufferToImage
		(
			cmd_data(cmd).handle,
			buffer.handle,
			texture.handle,
			VK_IMAGE_LAYOUT_GENERAL,
			1u,
			&region
		);
	}
}

void gpu_copy_from_texture(GPUCommandBuffer cmd, GPUTexture src, const GPUPointer& dst, u32 mips, u32 layers)
{
	assert(dst.handle);
	auto& buffer = gpu_context->buffers[dst.handle - 1];
	auto& texture = gpu_context->textures[src];

	VkBufferImageCopy region
	{
		.bufferOffset = dst.offset,
		.imageSubresource =
		{
			.aspectMask = format_to_vk_aspect(texture.format),
			.mipLevel = 0,
			.baseArrayLayer = 0,
			.layerCount = layers
		},
		.imageOffset = {0, 0, 0},
		.imageExtent = {texture.size.x, texture.size.y, texture.size.z}
	};

	for(u32 i = 0; i < mips; i++)
	{
		if(i > 0)
		{
			region.bufferOffset += gpu_format_size(texture.format, region.imageExtent.width, region.imageExtent.height, region.imageExtent.depth) * layers;
			region.imageSubresource.mipLevel = i;
			region.imageExtent.width = region.imageExtent.width > 1 ? region.imageExtent.width / 2 : 1u;
			region.imageExtent.height = region.imageExtent.height > 1 ? region.imageExtent.height / 2 : 1u;
			region.imageExtent.depth = region.imageExtent.depth > 1 ? region.imageExtent.depth / 2 : 1u;
		}

		vkCmdCopyImageToBuffer
		(
			cmd_data(cmd).handle,
			texture.handle,
			VK_IMAGE_LAYOUT_GENERAL,
			buffer.handle,
			1u,
			&region
		);
	}
}

void gpu_barrier(GPUCommandBuffer cmd, GPUStage src, GPUStage dst, GPUHazard hazards)
{
	VkMemoryBarrier2 barrier;
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
	barrier.pNext = nullptr;
	
	barrier.srcStageMask = gpu_stage_to_vk(src);
	barrier.dstStageMask = gpu_stage_to_vk(dst);
	barrier.srcAccessMask = 0;
	barrier.dstAccessMask = 0;

	if(hazards == GPU_HAZARD_NONE || hazards & GPU_HAZARD_MEMORY)
	{
		barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
	}

	if(hazards & GPU_HAZARD_INDIRECT_ARGS)
	{
		barrier.srcAccessMask |= VK_ACCESS_2_SHADER_WRITE_BIT;
		barrier.dstAccessMask |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
	}

	if(hazards & GPU_HAZARD_DEPTH_STENCIL)
	{
		barrier.srcAccessMask |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		barrier.dstAccessMask |= (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
	}

	const VkDependencyInfo dep
	{
		.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
		.pNext = nullptr,
		.dependencyFlags = 0,
		.memoryBarrierCount = 1u,
		.pMemoryBarriers = &barrier,
		.bufferMemoryBarrierCount = 0u,
		.pBufferMemoryBarriers = nullptr,
		.imageMemoryBarrierCount = 0u,
		.pImageMemoryBarriers = nullptr
	};
	
	vkCmdPipelineBarrier2(cmd_data(cmd).handle, &dep);
}

void gpu_texture_layout_transition(GPUCommandBuffer cmd, GPUTexture tex, GPUStage src_stage, GPUStage dst_stage, GPUTextureLayout src_layout, GPUTextureLayout dst_layout, GPUQueue src_queue, GPUQueue dst_queue)
{
	auto& texture = gpu_context->textures[tex];

	VkImageMemoryBarrier2 barrier;
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
	barrier.pNext = nullptr;
	barrier.image = texture.handle;
	barrier.subresourceRange = 
	{
		format_to_vk_aspect(texture.format), 
		0,
		VK_REMAINING_MIP_LEVELS,
		0,
		VK_REMAINING_ARRAY_LAYERS
	};	

	barrier.srcStageMask = gpu_stage_to_vk(src_stage);
	barrier.dstStageMask = gpu_stage_to_vk(dst_stage);
	barrier.oldLayout = texlayout_to_vk(src_layout);
	barrier.newLayout = texlayout_to_vk(dst_layout);

	if(src_layout == GPU_TEXTURE_LAYOUT_GENERAL)
		barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;	
	else
		barrier.srcAccessMask = 0;

	if(dst_layout == GPU_TEXTURE_LAYOUT_GENERAL)
		barrier.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
	else
		barrier.dstAccessMask = 0;

	if(src_queue != GPU_QUEUE_INVALID)
		barrier.srcQueueFamilyIndex = gpu_context->queue_data[src_queue - 1].family;
	else
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

	if(dst_queue != GPU_QUEUE_INVALID)
		barrier.dstQueueFamilyIndex = gpu_context->queue_data[dst_queue - 1].family;
	else
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

	const VkDependencyInfo dep
	{
		.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
		.pNext = nullptr,
		.dependencyFlags = 0,
		.memoryBarrierCount = 0u,
		.pMemoryBarriers = nullptr,
		.bufferMemoryBarrierCount = 0u,
		.pBufferMemoryBarriers = nullptr,
		.imageMemoryBarrierCount = 1u,
		.pImageMemoryBarriers = &barrier
	};

	vkCmdPipelineBarrier2(cmd_data(cmd).handle, &dep);
}

void gpu_wait_signal(GPUCommandBuffer cmd, GPUStage dst_stage, GPUSemaphore sem, u64 timeline)
{
	auto& record = cmd_data(cmd);
	assert(!record.wait_signal.object && "Command buffer already waiting on signal");
	record.wait_signal =
	{
		sem,
		timeline,
		dst_stage
	};
}

void gpu_emit_signal(GPUCommandBuffer cmd, GPUStage src_stage, GPUSemaphore sem, u64 timeline)
{
	assert(sem);
	auto& record = cmd_data(cmd);
	assert(!record.emit_signal.object && "Command buffer already emitting signal");
	record.emit_signal =
	{
		sem,
		timeline, 
		src_stage
	};
}

void gpu_reset_timestamps(GPUCommandBuffer cmd, u32 first, u32 count)
{
	assert(first + count < max_timestamps);

	u64 end = max_timestamps;
	if(count != ~0u)
		end = std::min<u64>((u64)first + count, max_timestamps);

	if(end <= first)
		return;

	vkCmdResetQueryPool(cmd_data(cmd).handle, gpu_context->timestamp_pool, first, (u32)(end - first));
}

void gpu_write_timestamp(GPUCommandBuffer cmd, GPUTimestamp slot, GPUStage stage)
{
	assert(slot < max_timestamps);

	auto stage_flags = gpu_stage_to_vk(stage);
	assert(stage_flags && "gpu_write_timestamp requires a nonzero stage");

	vkCmdWriteTimestamp2(cmd_data(cmd).handle, stage_flags, gpu_context->timestamp_pool, slot);
}

bool gpu_read_timestamp(GPUTimestamp slot, u64& ns)
{
	assert(slot < max_timestamps);

	if(!gpu_context->timestamp_mask)
		return false;

	u64 ticks = 0;
	auto result = vkGetQueryPoolResults(gpu_context->device, gpu_context->timestamp_pool, slot, 1u, sizeof(u64), &ticks, sizeof(u64), VK_QUERY_RESULT_64_BIT);
	if(result == VK_NOT_READY)
		return false;

	gpu_check_result(result, "vkGetQueryPoolResults");

	ticks &= gpu_context->timestamp_mask;
	ns = static_cast<u64>(static_cast<double>(ticks) * static_cast<double>(gpu_context->timestamp_period));
	return true;
}

bool gpu_read_timestamp(GPUTimestamp slot, u64& ns, u32& available)
{
	assert(slot < max_timestamps);
	available = 0;

	if(!gpu_context->timestamp_mask)
		return true;

	std::array<u64, 2> data{};
	auto result = vkGetQueryPoolResults(gpu_context->device, gpu_context->timestamp_pool, slot, 1u,
		sizeof(data), data.data(), sizeof(data), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

	if(result == VK_NOT_READY)
		return true;

	if(result != VK_SUCCESS)
		return false;

	available = static_cast<u32>(data[1]);
	if(available)
	{
		const u64 ticks = data[0] & gpu_context->timestamp_mask;
		ns = static_cast<u64>(static_cast<double>(ticks) * static_cast<double>(gpu_context->timestamp_period));
	}

	return true;
}

void gpu_set_pipeline(GPUCommandBuffer cmd, GPUPipeline pipe)
{
	auto& record = cmd_data(cmd);
	auto cb = record.handle;
	record.bound_pipe = pipe;

	assert(pipe);
	assert(pipe <= gpu_context->pipelines.size());
	auto& data = gpu_context->pipelines[pipe - 1];

	auto bindpoint = data.is_compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
	vkCmdBindPipeline(cb, bindpoint, data.handle);

	vkCmdBindDescriptorSets(cb, bindpoint, data.layout, 1u, 1u, &gpu_context->bindless_descriptor_set, 0u, nullptr);
}

static const GPUPipelineData& bound_pipeline(GPUCommandBuffer cmd)
{
	const GPUPipeline bound = cmd_data(cmd).bound_pipe;
	assert(bound);
	assert(bound <= gpu_context->pipelines.size());
	return gpu_context->pipelines[bound - 1];
}

void gpu_set_depth_stencil_state(GPUCommandBuffer cmd, const GPUDepthStencilDesc& state)
{
	assert(cmd_data(cmd).bound_pipe);
	auto cb = cmd_data(cmd).handle;

	vkCmdSetDepthCompareOp(cb, compare_op_to_vk(state.depth_test));
        vkCmdSetDepthTestEnable(cb, state.depth_mode > 0);
        vkCmdSetDepthWriteEnable(cb, (state.depth_mode & GPU_DEPTH_WRITE) ? true : false);
        vkCmdSetDepthClampEnableEXT(cb, (state.depth_mode & GPU_DEPTH_CLAMP) ? true : false);
}

void gpu_write_cbuffer_descriptor(GPUCommandBuffer cmd, const GPUPointer& cbuffer)
{
	const auto& pipe = bound_pipeline(cmd);
	assert(pipe.pdsl);
	assert(cbuffer.handle);

	const VkDescriptorBufferInfo cbuffer_info
	{
		.buffer = gpu_context->buffers[cbuffer.handle - 1].handle,
		.offset = cbuffer.offset,
		.range = VK_WHOLE_SIZE
	};

	const VkWriteDescriptorSet ds_write
	{
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.pNext = nullptr,
		.dstSet = VK_NULL_HANDLE,
		.dstBinding = 0,
		.dstArrayElement = 0,
		.descriptorCount = 1u,
		.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		.pImageInfo = nullptr,
		.pBufferInfo = &cbuffer_info,
		.pTexelBufferView = nullptr
	};

	auto bindpoint = pipe.is_compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
	vkCmdPushDescriptorSet(cmd_data(cmd).handle, bindpoint, pipe.layout, 0u, 1u, &ds_write);
}	

void gpu_dispatch(GPUCommandBuffer cmd, void* data, uvec3 dim)
{
	const auto& pipe = bound_pipeline(cmd);
	assert(pipe.is_compute);
	auto cb = cmd_data(cmd).handle;
   
	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDispatch(cb, dim.x, dim.y, dim.z);
}

void gpu_dispatch_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& dim)
{
	const auto& pipe = bound_pipeline(cmd);
	assert(pipe.is_compute);
	auto cb = cmd_data(cmd).handle;
	assert(dim.handle);	
	auto& buffer = gpu_context->buffers[dim.handle - 1];
	assert(dim.offset < buffer.size);

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);


	vkCmdDispatchIndirect(cb, buffer.handle, dim.offset);
}

void gpu_begin_renderpass(GPUCommandBuffer cmd, const GPURenderPassDesc& rp)
{
	std::array<VkRenderingAttachmentInfo, max_color_attachments> attachments;
	u32 att_count = 0;

	u32 w = 0;
	u32 h = 0;

	for(const auto& att : rp.color_targets)
	{
		assert(att_count < max_color_attachments && "render pass has too many color attachments!");
		if(!att.texture)
			continue;

		auto& new_att = attachments[att_count++];

		new_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		new_att.pNext = nullptr;
		
		auto view = att.view;
		auto& tex = gpu_context->textures[att.texture];
		if(view.format == GPU_FORMAT_UNDEFINED)
			view.format = tex.format;

		if((w && w != tex.size.w) || (h && h != tex.size.h))
			log::warn("gpu_begin_renderpass: mismatched attachment sizes {}x{} != {}x{}", w, h, tex.size.w, tex.size.h); 

		w = tex.size.w;
		h = tex.size.h;

		new_att.imageView = get_or_create_image_view(tex, view);
		new_att.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
		new_att.resolveMode = VK_RESOLVE_MODE_NONE;
		new_att.resolveImageView = VK_NULL_HANDLE;
		new_att.resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		new_att.loadOp = load_op_to_vk(att.load_op);
	        new_att.storeOp = store_op_to_vk(att.store_op);
		new_att.clearValue.color = {att.clear, att.clear, att.clear, att.clear};	
	}

	VkImageView depth_view = VK_NULL_HANDLE;
	if(rp.depth_target.texture)
	{
		auto view = rp.depth_target.view;
		auto& tex = gpu_context->textures[rp.depth_target.texture];
		if(view.format == GPU_FORMAT_UNDEFINED)
			view.format = tex.format;

		depth_view = get_or_create_image_view(tex, view);
		
		if((w && w != tex.size.w) || (h && h != tex.size.h))
			log::warn("gpu_begin_renderpass: mismatched attachment sizes {}x{} != {}x{}", w, h, tex.size.w, tex.size.h); 

		w = tex.size.w;
		h = tex.size.h;
	}

	VkRenderingAttachmentInfo depth
	{
		.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
		.pNext = nullptr,
		.imageView = depth_view,
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
		.resolveMode = VK_RESOLVE_MODE_NONE,
		.resolveImageView = VK_NULL_HANDLE,
		.resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		.loadOp = load_op_to_vk(rp.depth_target.load_op),
		.storeOp = store_op_to_vk(rp.depth_target.store_op),
		.clearValue = {.depthStencil={rp.depth_target.clear, 0}}
	};

	VkRect2D render_area =
	{
		{
		static_cast<s32>(rp.render_area.x),
		static_cast<s32>(rp.render_area.y)
		},
		{rp.render_area.z, rp.render_area.w}
	};

	if(rp.render_area.z == 0)
		render_area.extent.width = w;
	if(rp.render_area.w == 0)
		render_area.extent.height = h;

	VkRenderingInfo render_info
	{
		.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
		.pNext = nullptr,
		.flags = 0,
		.renderArea = render_area, 
		.layerCount = 1,
		.viewMask = 0,
		.colorAttachmentCount = att_count,
		.pColorAttachments = attachments.data(),
		.pDepthAttachment = (depth.imageView != VK_NULL_HANDLE) ? &depth : nullptr,
		.pStencilAttachment = nullptr
	};

	auto cb = cmd_data(cmd).handle;

	vkCmdBeginRendering(cb, &render_info);

	VkViewport viewport
	{
		static_cast<float>(render_area.offset.x),
		static_cast<float>(render_area.offset.y),
		static_cast<float>(render_area.extent.width), 
		static_cast<float>(render_area.extent.height),
	       	0.0f, 1.0f
	};
	
	vkCmdSetViewport(cb, 0u, 1u, &viewport);
	vkCmdSetScissor(cb, 0u, 1u, &render_area);
	
	vkCmdSetCullMode(cb, VK_CULL_MODE_NONE);
	vkCmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
	vkCmdSetDepthTestEnable(cb, false);
	vkCmdSetDepthWriteEnable(cb, false);
	vkCmdSetDepthClampEnableEXT(cb, false);
}

void gpu_end_renderpass(GPUCommandBuffer cmd)
{
	auto cb = cmd_data(cmd).handle;
	vkCmdEndRendering(cb);
}

void gpu_set_scissor(GPUCommandBuffer cmd, uvec4 scissor)
{
	VkRect2D vkscissor
	{
		{
		static_cast<s32>(scissor.x),
		static_cast<s32>(scissor.y)
		},
		{scissor.z, scissor.w}
	};

	vkCmdSetScissor(cmd_data(cmd).handle, 0u, 1u, &vkscissor);
}

void gpu_set_cullmode(GPUCommandBuffer cmd, GPUCullMode mode)
{
	vkCmdSetCullMode(cmd_data(cmd).handle, raster_cullmode_to_vk(mode)); 
}

void gpu_bind_index_buffer(GPUCommandBuffer cmd, const GPUPointer& ibuf, GPUIndexType type)
{
	assert(ibuf.handle);
	auto& buffer = gpu_context->buffers[ibuf.handle - 1];
	assert(ibuf.offset < buffer.size);

	vkCmdBindIndexBuffer(cmd_data(cmd).handle, buffer.handle, ibuf.offset, index_type_to_vk(type));	
}

void gpu_draw(GPUCommandBuffer cmd, void* data, u32 vertex_count, u32 instance_count, u32 base_vertex, u32 base_instance)
{
	const auto& pipe = bound_pipeline(cmd);
	auto cb = cmd_data(cmd).handle;

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDraw(cb, vertex_count, instance_count, base_vertex, base_instance);
}

void gpu_draw_indexed(GPUCommandBuffer cmd, void* data, u32 index_count, u32 instance_count, u32 base_index, u32 base_vertex, u32 base_instance)
{
	const auto& pipe = bound_pipeline(cmd);
	auto cb = cmd_data(cmd).handle;

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawIndexed(cb, index_count, instance_count, base_index, base_vertex, base_instance);
}

void gpu_draw_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& commands, u32 draw_count)
{
	const auto& pipe = bound_pipeline(cmd);
	assert(commands.handle);
	auto cb = cmd_data(cmd).handle;
	auto& commands_buffer = gpu_context->buffers[commands.handle - 1];
	assert(commands.offset + (draw_count * sizeof(GPUIndirectCommand)) <= commands_buffer.size);

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawIndirect(cb, commands_buffer.handle, commands.offset, draw_count, sizeof(GPUIndirectCommand));
}

void gpu_draw_indexed_indirect_count(GPUCommandBuffer cmd, void* data, const GPUPointer& commands, const GPUPointer& draw_count, u32 max_draw_count)
{
	const auto& pipe = bound_pipeline(cmd);
	assert(commands.handle);
	assert(draw_count.handle);
	auto cb = cmd_data(cmd).handle;
	auto& commands_buffer = gpu_context->buffers[commands.handle - 1];
	auto& draw_count_buffer = gpu_context->buffers[draw_count.handle - 1];
	assert(commands.offset + (max_draw_count * sizeof(GPUIndexedIndirectCommand)) <= commands_buffer.size);
	assert(draw_count.offset + sizeof(u32) <= draw_count_buffer.size);

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawIndexedIndirectCount(cb, commands_buffer.handle, commands.offset, draw_count_buffer.handle, draw_count.offset, max_draw_count, sizeof(GPUIndexedIndirectCommand));
}

void gpu_dispatch_mesh(GPUCommandBuffer cmd, void* data, uvec3 dim)
{
	const auto& pipe = bound_pipeline(cmd);
	auto cb = cmd_data(cmd).handle;
	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawMeshTasksEXT(cb, dim.x, dim.y, dim.z);
}

void gpu_dispatch_mesh_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& dim, u32 draw_count)
{
	const auto& pipe = bound_pipeline(cmd);
	assert(dim.handle);
	auto cb = cmd_data(cmd).handle;
	auto& dim_buffer = gpu_context->buffers[dim.handle - 1];
	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawMeshTasksIndirectEXT(cb, dim_buffer.handle, dim.offset, draw_count, sizeof(uvec3)); 
}

static VkSurfaceFormatKHR choose_swapchain_format(std::span<VkSurfaceFormatKHR> formats)
{
	for(const auto& format : formats)
	{
		if(format.format == VK_FORMAT_B8G8R8A8_SRGB &&
		   format.colorSpace == VK_COLORSPACE_SRGB_NONLINEAR_KHR)
			return format;
	}

	log::warn("gpu_vulkan: requested swapchain format BGRA8_SRGB unsupported, using fallback format");
	return formats[0];
}

static VkExtent2D find_swapchain_extent(const VkSurfaceCapabilitiesKHR& caps)
{
	VkExtent2D real_extent = caps.currentExtent;

	real_extent.width = std::max
	(
		caps.minImageExtent.width,
		std::min(caps.maxImageExtent.width, real_extent.width)
	);

	real_extent.height = std::max
	(
		caps.minImageExtent.height,
		std::min(caps.maxImageExtent.height, real_extent.height)
	);

	return real_extent;
}

static u32 determine_image_count(const VkSurfaceCapabilitiesKHR& caps)
{
	u32 count = 3;
	if(caps.minImageCount > 0 && caps.minImageCount > count)
		count = caps.minImageCount;

	if(caps.maxImageCount > 0 && count > caps.maxImageCount)
		count = caps.maxImageCount;

	return count;
}

static void gpu_create_swapchain()
{
	VkSurfaceCapabilitiesKHR capabilities;
	vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &capabilities);

	u32 fmt_count = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &fmt_count, nullptr);
	std::vector<VkSurfaceFormatKHR> formats(fmt_count);
	vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &fmt_count, formats.data());
	
	u32 pmode_count = 0;
	vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &pmode_count, nullptr);
	std::vector<VkPresentModeKHR> present_modes(pmode_count);
	vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &pmode_count, present_modes.data());

	VkSurfaceFormatKHR format = choose_swapchain_format(formats);	
	VkExtent2D extent = find_swapchain_extent(capabilities);

	VkSwapchainCreateInfoKHR swapchain_ci
	{
		.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
		.pNext = nullptr,
		.surface = gpu_context->swapchain_surface,
		.minImageCount = determine_image_count(capabilities),
		.imageFormat = format.format,
		.imageColorSpace = format.colorSpace,
		.imageExtent = extent,
		.imageArrayLayers = 1,
		.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
		.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.queueFamilyIndexCount = 0,
		.pQueueFamilyIndices = nullptr,
		.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
		.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
		.presentMode = gpu_context->swapchain_pmode,
		.clipped = true,
		.oldSwapchain = VK_NULL_HANDLE
	};

	auto result = vkCreateSwapchainKHR(gpu_context->device, &swapchain_ci, nullptr, &gpu_context->swapchain);
	gpu_check_result(result, "vkCreateSwapchainKHR");

	u32 image_count{0};
	vkGetSwapchainImagesKHR(gpu_context->device, gpu_context->swapchain, &image_count, nullptr);
	std::vector<VkImage> swapchain_images(image_count);
	vkGetSwapchainImagesKHR(gpu_context->device, gpu_context->swapchain, &image_count, swapchain_images.data());

	gpu_context->swapchain_textures.reserve(image_count);

	u32 swap_image_index = 0;
	for(auto img : swapchain_images)
	{
		gpu_context->textures.push_back(GPUTextureData{img, VK_NULL_HANDLE, uvec3{extent.width, extent.height, 1u}, GPU_FORMAT_BGRA8_SRGB});
		gpu_context->swapchain_textures.push_back(GPUTexture{static_cast<u32>(gpu_context->textures.size() - 1)});
		set_object_name(std::bit_cast<u64>(img), VK_OBJECT_TYPE_IMAGE, std::format("swapchain[{}]", swap_image_index++));
	}
}

static void gpu_cleanup_swapchain()
{
	for(auto tex : gpu_context->swapchain_textures)
	{
		auto& texture = gpu_context->textures[tex];
		for(auto& view : texture.views)
			vkDestroyImageView(gpu_context->device, view.handle, nullptr);

		texture.handle = VK_NULL_HANDLE;
	}
	gpu_context->swapchain_textures.clear();

	vkDestroySwapchainKHR(gpu_context->device, gpu_context->swapchain, nullptr);
}

void gpu_swapchain_init(window_t wnd)
{
	if(!SDL_Vulkan_CreateSurface(reinterpret_cast<SDL_Window*>(wnd), gpu_context->instance, nullptr, &gpu_context->swapchain_surface))
	{
		auto msg = std::format("gpu_vulkan: failed to create surface: {}", SDL_GetError());
		panic(msg.c_str());
	}

	gpu_context->swapchain_pmode = VK_PRESENT_MODE_IMMEDIATE_KHR; 
	gpu_create_swapchain();
	gpu_context->swapchain_dirty = false;
}

GPUTexture gpu_swapchain_acquire_next(GPUSemaphore sem)
{
	assert(sem);
	ZoneScoped;
	u32 image_index{0};
	
	for(;;)
	{
		auto result = vkAcquireNextImageKHR(gpu_context->device, gpu_context->swapchain, 1000000000ull, gpu_context->semaphores[sem - 1], nullptr, &image_index);
	
		if(result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
		{
			gpu_context->current_swapchain_index = image_index;
			gpu_context->swapchain_dirty = (result == VK_SUBOPTIMAL_KHR);
			gpu_context->acquire_timeouts = 0;
			break;
		}
		else if(result == VK_ERROR_OUT_OF_DATE_KHR)
		{
			gpu_context->swapchain_dirty = true;
			gpu_wait_idle();
			gpu_cleanup_swapchain();
			gpu_create_swapchain();
			continue;
		}
		else if(result == VK_TIMEOUT)
		{
			if(++gpu_context->acquire_timeouts >= 3)
				gpu_diag_report(std::format("swapchain acquire stalled: {} consecutive timeouts (present queue not progressing)", gpu_context->acquire_timeouts));
			continue;
		}

		gpu_check_result(result, "vkAcquireNextImageKHR");
	}

	return gpu_context->swapchain_textures[image_index];
}

void gpu_swapchain_present(GPUQueue queue, GPUSemaphore sem)
{
	ZoneScoped;
	assert(queue > GPU_QUEUE_INVALID);
	assert(sem);
	VkSemaphore present_sem = gpu_context->semaphores[sem - 1];

	VkPresentInfoKHR present_info
	{
		.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
		.pNext = nullptr,
		.waitSemaphoreCount = 1u,
		.pWaitSemaphores = &present_sem,
		.swapchainCount = 1u,
		.pSwapchains = &gpu_context->swapchain,
		.pImageIndices = &gpu_context->current_swapchain_index,
		.pResults = nullptr
	};

	auto result = vkQueuePresentKHR(gpu_context->queue_data[queue - 1].handle, &present_info);
	if(result == VK_ERROR_OUT_OF_DATE_KHR || gpu_context->swapchain_dirty)
	{
		gpu_wait_idle();
		gpu_cleanup_swapchain();
		gpu_create_swapchain();
		gpu_context->swapchain_dirty = false;
		return;
	}

	if(result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
		gpu_check_result(result, "vkQueuePresentKHR");

	if(result == VK_SUBOPTIMAL_KHR)
		log::warn("vkQueuePresentKHR returned {}", string_VkResult(result));
}

bool gpu_swapchain_set_present_mode(GPUPresentMode mode)
{
	auto new_mode = present_mode_to_vk(mode);

	if(gpu_context->swapchain_pmode == new_mode)
		return true;

	gpu_context->swapchain_pmode = new_mode;
	gpu_context->swapchain_dirty = true;
	return true;
}

const GPUProperties& gpu_get_properties()
{
	return gpu_context->props;
}

}
