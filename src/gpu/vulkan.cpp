#include <penumbra/gpu.h>
#include <penumbra/base.h>
#include <penumbra/log.h>

#include "vk_util.hpp"
#include "diagnostics.hpp"

#include <volk.h>
#include <vulkan/vk_enum_string_helper.h>
#include <SDL3/SDL_vulkan.h>
#include <SDL3/SDL_error.h>
#include <tracy/Tracy.hpp>

#include <string.h>

namespace penumbra {

// Backing .rodata stores C strings, construct slices for convenient data/len fields
constexpr static const char* ro_default_instance_extensions[] = {
	VK_EXT_DEBUG_UTILS_EXTENSION_NAME
};

constexpr static Slice<const char* const> default_instance_extensions = ro_default_instance_extensions;

constexpr static const char* ro_default_device_extensions[] = {
	VK_KHR_SWAPCHAIN_EXTENSION_NAME,
	VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME
};

constexpr static Slice<const char* const> default_device_extensions = ro_default_device_extensions;

constexpr static VkDynamicState ro_dynamic_states[] =  {
	VK_DYNAMIC_STATE_VIEWPORT,
	VK_DYNAMIC_STATE_SCISSOR,
	VK_DYNAMIC_STATE_CULL_MODE,
	VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
	VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
	VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
	VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT
};

constexpr static Slice<const VkDynamicState> dynamic_states = ro_dynamic_states;

// For Tracy instrumentation, keep as C string
constexpr const char* heap_names[] = {
	"GPU_HEAP_HOST",
	"GPU_HEAP_PRIVATE",
	"GPU_HEAP_MAPPED",
	"GPU_HEAP_READBACK"
};

constexpr static usize max_bindless_textures = 65536;
constexpr static usize max_bindless_samplers = 32;
constexpr static usize sem_wait_timeout = 1000000000;
constexpr static usize max_shader_stages = 2;
constexpr static usize max_color_attachments = 8;
constexpr static usize max_command_buffers = 16;
constexpr static usize max_tex_views = 16;
constexpr static usize max_queues = 3;
constexpr static u32 max_timestamps = 256;

enum ResourceHeapIndex {
	BINDLESS_SAMPLERS,
	BINDLESS_TEXTURES,
	BINDLESS_RWTEXTURES
};

struct CB_Signal {
	GPUSemaphore object;
	u64 value;
	GPUStage stage;
};

struct GPUCommandBufferData {
	VkCommandBuffer handle;

	GPUPipeline bound_pipe;

	CB_Signal wait_signal;
	CB_Signal emit_signal;

	String label;
};

struct GPUCommandAllocatorData {
	GPUCommandBufferData records[max_command_buffers];
	
	GPUQueue queue{GPU_QUEUE_INVALID};
	VkCommandPool pool{VK_NULL_HANDLE};
	u32 used{0u};
	u32 allocated{0u};
};

struct QueueData {
	VkQueue handle;
	VkSemaphore semaphore;
	u64 timeline{0u};

	u32 family;

	bool alias{false};
};

struct BindlessResourceHeap {
	Array<u32> freelist;
	u32 free_count;
	u32 bump;
	u32 max_count;
};

struct GPUBuffer {
	VkBuffer handle;
	VkDeviceMemory allocation;
	void* mapped;
	usize size;
	GPUMemoryHeap heap;
};

struct ImageViewInfo {
	VkImageView handle;
	GPUViewDesc desc;
};

struct GPUTextureData {
	VkImage handle;
	VkDeviceMemory allocation;
	GPUExtent3D size;
	GPUFormat format;
	u8 view_count;
	ImageViewInfo views[max_tex_views];
};

struct GPUPipelineLayout {
	VkPipelineLayout pipe_layout;
	VkDescriptorSetLayout descriptor_layout;
};

struct GPUPipelineData {
	VkPipeline handle;
	VkPipelineLayout layout;
	VkDescriptorSetLayout pdsl;
	u32 cbuffer_size;
	u32 pconst_stage;
	u32 pconst_size;
	bool is_compute;
};

struct gpu_context_t {
	VkInstance instance;
	VkPhysicalDevice phys_device;
	VkDevice device;

	QueueData queue_data[max_queues];
	u32 queue_count;

	// Fixed lifetime, destroyed on subsystem shutdown
	Array<VkSemaphore> semaphores;
	Array<VkSampler> samplers;
	
	Pool<GPUPipelineData> pipelines;
	Pool<GPUCommandAllocatorData> command_allocators;
	Pool<GPUBuffer> buffers;
	Pool<GPUTextureData> textures;

	VkDescriptorSetLayout empty_descriptor_layout;	
	VkDescriptorSetLayout bindless_descriptor_layout;
	VkDescriptorPool bindless_descriptor_pool;
	VkDescriptorSet bindless_descriptor_set;

	BindlessResourceHeap bindless_texture_heap;
	BindlessResourceHeap bindless_rwtexture_heap;
	BindlessResourceHeap bindless_sampler_heap;

	VkSurfaceKHR swapchain_surface;
	VkSwapchainKHR swapchain;
	VkPresentModeKHR swapchain_pmode;

	Array<GPUTexture> swapchain_textures;
	u32 current_swapchain_index;
	bool swapchain_dirty;
	u32 acquire_timeouts;

	GPUProperties props;

	VkQueryPool timestamp_pool;
	u64 timestamp_mask;
	f32 timestamp_period;
};

static Arena gpu_arena;
static gpu_context_t* gpu_context = nullptr;

static void set_object_name(u64 handle, VkObjectType type, String name) 
{
	if(!vkSetDebugUtilsObjectNameEXT || !handle)
		return;

	auto scratch = scratch_get();
	const char* str = str_to_cstr(scratch.arena, name);

	const VkDebugUtilsObjectNameInfoEXT name_info {
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
		.pNext = nullptr,
		.objectType = type,
		.objectHandle = handle,
		.pObjectName = str
	};
	vkSetDebugUtilsObjectNameEXT(gpu_context->device, &name_info);

	scratch_end(scratch);
}

static void gpu_check_result(VkResult result, String func)
{
	if(result == VK_SUCCESS)
		return;

	if(result == VK_ERROR_DEVICE_LOST)
		gpu_diag_report(STR_PRI " returned VK_ERROR_DEVICE_LOST", STR_FMT(func));

	panic("gpu: " STR_PRI " failed: %s", STR_FMT(func), string_VkResult(result));
}

static u32 get_memory_type(u32 type, VkMemoryPropertyFlags flags)
{
	VkPhysicalDeviceMemoryProperties2 mp {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2,
		.pNext = nullptr
	};

	vkGetPhysicalDeviceMemoryProperties2(gpu_context->phys_device, &mp);

	for(u32 i = 0; i < mp.memoryProperties.memoryTypeCount; i++) {
		if((type & 1) == 1) {
			if((mp.memoryProperties.memoryTypes[i].propertyFlags & flags) == flags)
				return i;
		}
		type >>= 1;
	}

	return UINT32_MAX;
}

static Slice<VkDeviceQueueCreateInfo> vulkan_device_create_queues(Slice<VkQueueFamilyProperties2> queue_families, Arena* arena)
{
	gpu_context->queue_data[0].family = VK_QUEUE_FAMILY_IGNORED; 
	gpu_context->queue_data[1].family = VK_QUEUE_FAMILY_IGNORED; 
	gpu_context->queue_data[2].family = VK_QUEUE_FAMILY_IGNORED; 

	for(u32 i = 0; i < queue_families.len; i++) {
		const auto& qfp = queue_families[i].queueFamilyProperties;

		if(qfp.queueFlags & VK_QUEUE_GRAPHICS_BIT) {
			gpu_context->queue_data[0].family = i;
			break;
		}
	}

	if(gpu_context->queue_data[0].family == VK_QUEUE_FAMILY_IGNORED)
		panic("gpu_vulkan: no graphics queue available");

	for(u32 i = 0; i < queue_families.len; i++) {
		const auto& qfp = queue_families[i].queueFamilyProperties;

		if(!(qfp.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
		    (qfp.queueFlags & VK_QUEUE_COMPUTE_BIT)) {
			gpu_context->queue_data[1].family = i;
			break;
		}
	}
	
	if(gpu_context->queue_data[1].family == VK_QUEUE_FAMILY_IGNORED) {
		gpu_context->queue_data[1].family = gpu_context->queue_data[0].family;
		gpu_context->queue_data[1].alias = true;
		log_warn("gpu_vulkan: compute queue is alias of gfx queue");
	}

	for(u32 i = 0; i < queue_families.len; i++) {
		const auto& qfp = queue_families[i].queueFamilyProperties;

		if(!(qfp.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
		   !(qfp.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
		    (qfp.queueFlags & VK_QUEUE_TRANSFER_BIT)) {
			gpu_context->queue_data[2].family = i;
			break;
		}
	}

	if(gpu_context->queue_data[2].family == VK_QUEUE_FAMILY_IGNORED) {
		gpu_context->queue_data[2].family = gpu_context->queue_data[0].family;
		gpu_context->queue_data[2].alias = true;
		log_warn("gpu_vulkan: transfer queue is alias of gfx queue");
	}

	u32 valid_bits = 64u;
	for(auto& queue : gpu_context->queue_data)
		valid_bits = u32_min(valid_bits, queue_families[queue.family].queueFamilyProperties.timestampValidBits);

	gpu_context->timestamp_mask = (valid_bits >= 64u) ? ~0ull : ((1ull << valid_bits) - 1ull);
	if(valid_bits == 0u)
		log_warn("gpu_vulkan: no queue family supports timestamp queries");

	f32* queue_priority = arena_push<f32>(arena, 1);
	*queue_priority = 1.0f;

	auto queue_ci = array_init<VkDeviceQueueCreateInfo>(arena, 3);

	u32 prev_family = 0xFFFFFFFF;
	gpu_context->queue_count = 0;
	for(auto& queue : gpu_context->queue_data) {
		if(queue.family == prev_family)
			continue;

		prev_family = queue.family;
		queue.alias = false;
		gpu_context->queue_count++;

		array_push(&queue_ci, {
			.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
			.pNext = nullptr,
			.flags = 0,
			.queueFamilyIndex = queue.family,
			.queueCount = 1,
			.pQueuePriorities = queue_priority
		});
	}

	return queue_ci;
}

static void vulkan_device_setup_queues()
{
	const VkSemaphoreTypeCreateInfo sem_type {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
		.pNext = nullptr,
		.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
		.initialValue = 0
	};

	const VkSemaphoreCreateInfo sem_ci {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		.pNext = &sem_type
	};

	for(u32 i = 0; i < max_queues; i++) {
		auto& queue = gpu_context->queue_data[i];
		vkGetDeviceQueue(gpu_context->device, queue.family, 0, &queue.handle);
		set_object_name(__builtin_bit_cast(u64, queue.handle), VK_OBJECT_TYPE_QUEUE, gpu_diag_queue_name(GPUQueue(i + 1)));
		vkCreateSemaphore(gpu_context->device, &sem_ci, nullptr, &queue.semaphore);
		queue.timeline = 0;
	}
}	

static VkPhysicalDevice vulkan_select_device(Slice<VkPhysicalDevice> devices, int index = -1) 
{
	bool found = false;
	u32 max_score = 0;
	VkPhysicalDevice candidate;

	for(usize i = 0; i < devices.len; i++) {
		auto phys = devices[i];
		if(index == i)
			return phys;

		u32 score = 0;
		VkPhysicalDeviceProperties2 props {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = nullptr
		};

		vkGetPhysicalDeviceProperties2(phys, &props);
		switch(props.properties.deviceType) {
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

		if(max_score < score) {
			max_score = score;
			found = true;
			candidate = phys;
		}
	}

	if(!found)
		panic("gpu_vulkan: no suitable devices found");
	
	return candidate;	
}

static void vulkan_create_device(VkPhysicalDevice phys)
{
	gpu_context->phys_device = phys;
	
	VkPhysicalDeviceProperties2 props {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
		.pNext = nullptr
	};

	vkGetPhysicalDeviceProperties2(gpu_context->phys_device, &props);

	gpu_context->props.device_name = str_push_copy(&gpu_arena, props.properties.deviceName);
	log_info("gpu_vulkan: selected render device: " STR_PRI, STR_FMT(gpu_context->props.device_name));
	gpu_context->timestamp_period = props.properties.limits.timestampPeriod;
	if(gpu_context->timestamp_period <= 0.0f)
		log_warn("gpu_vulkan: device does not support timestamp queries");

	auto scratch = scratch_get();
	
	u32 qf_count{0};
	vkGetPhysicalDeviceQueueFamilyProperties2(gpu_context->phys_device, &qf_count, nullptr);

	auto queue_families = array_init<VkQueueFamilyProperties2>(scratch.arena, qf_count);
	for(u32 i = 0; i < qf_count; i++) {
		array_push(&queue_families, {
			.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2,
			.pNext = nullptr
		});
	}
	vkGetPhysicalDeviceQueueFamilyProperties2(gpu_context->phys_device, &qf_count, queue_families.data);

	auto queue_ci = vulkan_device_create_queues(queue_families, scratch.arena);

	u32 dev_ext_count = 0u;
       	vkEnumerateDeviceExtensionProperties(gpu_context->phys_device, nullptr, &dev_ext_count, nullptr);	
	auto dev_supported_ext = array_init<VkExtensionProperties>(scratch.arena, dev_ext_count);
	vkEnumerateDeviceExtensionProperties(gpu_context->phys_device, nullptr, &dev_ext_count, dev_supported_ext.data);
	dev_supported_ext.len = dev_ext_count;

	auto device_extensions = array_init<const char*>(scratch.arena, 16);
	for(auto ext: default_device_extensions)
		array_push(&device_extensions, ext);

	bool has_ds3 = false;
	bool has_unified_layouts = false;
	bool has_mesh_shader = false;

	for(auto& ext : dev_supported_ext) {
		if(!has_ds3 && strncmp(ext.extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME, VK_MAX_EXTENSION_NAME_SIZE) == 0)
			has_ds3 = true;

		if(!has_unified_layouts && strncmp(ext.extensionName, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME, VK_MAX_EXTENSION_NAME_SIZE) == 0)
			has_unified_layouts = true;

		if(!has_mesh_shader && strncmp(ext.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME, VK_MAX_EXTENSION_NAME_SIZE) == 0)
			has_mesh_shader = true;
	}

	if(!has_ds3) 
		panic("gpu_vulkan: unsupported extension %s", VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);

	if(!has_unified_layouts)
		log_warn("gpu_vulkan: %s unsupported: performance might suffer!", VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
	else
		array_push(&device_extensions, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);

	if(has_mesh_shader)
		array_push(&device_extensions, VK_EXT_MESH_SHADER_EXTENSION_NAME);

	gpu_context->props.mesh_shader_support = has_mesh_shader;

	VkPhysicalDeviceMeshShaderFeaturesEXT msext {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
		.pNext = nullptr,
		.meshShader = true
	};

	VkPhysicalDeviceExtendedDynamicState3FeaturesEXT ds3ext {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT,
		.pNext = has_mesh_shader ? &msext : nullptr,
		.extendedDynamicState3DepthClampEnable = true
	};

	VkPhysicalDeviceRobustness2FeaturesEXT chain_rob2 {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
		.pNext = &ds3ext,
		.nullDescriptor = true
	};

	VkPhysicalDeviceVulkan14Features chain_vk14 {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
		.pNext = &chain_rob2,
		.indexTypeUint8 = true,
		.maintenance5 = true,
		.pushDescriptor = true
	};

	VkPhysicalDeviceVulkan13Features chain_vk13 {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
		.pNext = &chain_vk14,
		.inlineUniformBlock = true,
		.shaderDemoteToHelperInvocation = true,
		.synchronization2 = true,
		.dynamicRendering = true
	};

	VkPhysicalDeviceVulkan12Features chain_vk12 {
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

	VkPhysicalDeviceVulkan11Features chain_vk11 {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
		.pNext = &chain_vk12,
		.storageBuffer16BitAccess = true,
		.multiview = true,
		.shaderDrawParameters = true
	};

	VkPhysicalDeviceFeatures2 chain_devf2 {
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

	const VkDeviceCreateInfo device_ci {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext = &chain_devf2,
		.queueCreateInfoCount = static_cast<u32>(queue_ci.len),
		.pQueueCreateInfos = queue_ci.data,
		.enabledLayerCount = 0,
		.ppEnabledLayerNames = nullptr,
		.enabledExtensionCount = static_cast<u32>(device_extensions.len),
		.ppEnabledExtensionNames = device_extensions.data,
		.pEnabledFeatures = nullptr
	};

	auto ext_msgb = str_builder_init(scratch.arena, 512);
	for(u32 i = 0; i < device_ci.enabledExtensionCount; i++)
		str_builder_appendf(&ext_msgb, "\n\t%s", device_ci.ppEnabledExtensionNames[i]);
	
	auto ext_msg = str_builder_commit(&ext_msgb);

	log_info("gpu_vulkan: device extensions: " STR_PRI, STR_FMT(ext_msg));

	scratch_end(scratch);

	auto status = vkCreateDevice(gpu_context->phys_device, &device_ci, nullptr, &gpu_context->device);
	gpu_check_result(status, "vkCreateDevice");

	volkLoadDevice(gpu_context->device);

	vulkan_device_setup_queues();
}
	
static void vulkan_context_init()
{
	if(volkInitialize() != VK_SUCCESS)
		panic("gpu_vulkan: failed to initialize volk loader");

	VkApplicationInfo app_info {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pNext = nullptr,
		.pApplicationName = "penumbra",
		.applicationVersion = 1,
		.pEngineName = "penumbra",
		.engineVersion = 1,
		.apiVersion = VK_API_VERSION_1_4
	};

	auto scratch = scratch_get();

	u32 sdl_ext_count = 0;
	auto sdl_ext_array = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);

	auto instance_extensions = array_init<const char*>(scratch.arena, sdl_ext_count + default_instance_extensions.len);
	for(auto ext : default_instance_extensions)
		array_push(&instance_extensions, ext);

	for(u32 i = 0; i < sdl_ext_count; i++)
		array_push(&instance_extensions, sdl_ext_array[i]);

	const VkInstanceCreateInfo instance_info {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.pApplicationInfo = &app_info,
		.enabledLayerCount = 0,
		.ppEnabledLayerNames = nullptr,
		.enabledExtensionCount = static_cast<u32>(instance_extensions.len),
		.ppEnabledExtensionNames = instance_extensions.data
	};

	auto ext_msgb = str_builder_init(scratch.arena, 512); 
	for(u32 i = 0; i < instance_info.enabledExtensionCount; i++)
		str_builder_appendf(&ext_msgb, "\n\t%s", instance_info.ppEnabledExtensionNames[i]);

	auto ext_msg = str_builder_commit(&ext_msgb);
	log_info("gpu_vulkan: instance extensions: " STR_PRI, STR_FMT(ext_msg));

	if(vkCreateInstance(&instance_info, nullptr, &gpu_context->instance) != VK_SUCCESS)
		panic("gpu_vulkan: failed to create instance");

	volkLoadInstance(gpu_context->instance);

	u32 pdev_count;
	vkEnumeratePhysicalDevices(gpu_context->instance, &pdev_count, nullptr);

	if(!pdev_count)
		panic("gpu_vulkan: no compatible devices present");

	auto phys_devices = array_init<VkPhysicalDevice>(scratch.arena, pdev_count);
	array_push_uninit(&phys_devices, pdev_count);
	vkEnumeratePhysicalDevices(gpu_context->instance, &pdev_count, phys_devices.data);

	auto devlist_msgb = str_builder_init(scratch.arena, 512);
	for(u32 i = 0; i < pdev_count; i++) {
		VkPhysicalDeviceProperties2 props {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = nullptr
		};

		vkGetPhysicalDeviceProperties2(phys_devices[i], &props);
		str_builder_appendf(&devlist_msgb, "\n\t%u: %s", i, props.properties.deviceName);
	}
	auto devlist_msg = str_builder_commit(&devlist_msgb);
	log_info("gpu_vulkan: enumerated render devices: " STR_PRI, STR_FMT(devlist_msg));

	auto sel_pdev = vulkan_select_device(Slice<VkPhysicalDevice>{phys_devices.data, pdev_count});
	scratch_end(scratch);
	
	vulkan_create_device(sel_pdev);
}

static BindlessResourceHeap resource_heap_init(Arena* arena, u32 max_count, u32 init_count)
{
	BindlessResourceHeap heap;
	heap.freelist = array_init<u32>(arena, max_count);
	heap.free_count = 0;
	heap.bump = init_count + 1;
	heap.max_count = max_count;
	return heap;
}

static u32 resource_heap_alloc(BindlessResourceHeap& heap)
{
	if(heap.free_count > 0) {
		--heap.free_count;
		return array_pop(&heap.freelist);
	}
	
	PENUMBRA_ASSERT(heap.bump < heap.max_count);
	return heap.bump++;
}

static void resource_heap_free(BindlessResourceHeap& heap, u32 index)
{
	PENUMBRA_ASSERT(index != UINT32_MAX && index != 0);
	PENUMBRA_ASSERT(heap.free_count < heap.max_count);
	array_push(&heap.freelist, index);
	heap.free_count++;
}

static void write_texture_descriptor_heap(VkImageView view, u32 dst_binding, u32 dst_index, VkDescriptorType type)
{
	const VkDescriptorImageInfo img_info {
		.sampler = VK_NULL_HANDLE,
		.imageView = view,
		.imageLayout = VK_IMAGE_LAYOUT_GENERAL
	};

	const VkWriteDescriptorSet ds_write {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.pNext = nullptr,
		.dstSet = gpu_context->bindless_descriptor_set,
		.dstBinding = dst_binding,
		.dstArrayElement = dst_index,
		.descriptorCount = 1,
		.descriptorType = type,
		.pImageInfo = &img_info,
		.pBufferInfo = nullptr,
		.pTexelBufferView = nullptr
	};

	vkUpdateDescriptorSets(gpu_context->device, 1u, &ds_write, 0u, nullptr);
}

static void vulkan_setup_descriptor_heaps()
{
	gpu_context->bindless_texture_heap = resource_heap_init(&gpu_arena, 65536, 0);
	gpu_context->bindless_rwtexture_heap = resource_heap_init(&gpu_arena, 65536, 0);
	gpu_context->bindless_sampler_heap = resource_heap_init(&gpu_arena, 32, 8);

	VkDescriptorSetLayoutCreateInfo elayout_ci {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.bindingCount = 0u,
		.pBindings = nullptr
	};
	
	vkCreateDescriptorSetLayout(gpu_context->device, &elayout_ci, nullptr, &gpu_context->empty_descriptor_layout);
	
	VkDescriptorBindingFlags bflags{VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT};

	VkDescriptorSetLayoutBinding bindings[3] = {
		{
			.binding = 0,
			.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
			.descriptorCount = max_bindless_samplers,
			.stageFlags = VK_SHADER_STAGE_ALL,
			.pImmutableSamplers = nullptr
		},
		{
			.binding = 1,
			.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
			.descriptorCount = max_bindless_textures,
			.stageFlags = VK_SHADER_STAGE_ALL,
			.pImmutableSamplers = nullptr
		},
		{
			.binding = 2,
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = max_bindless_textures,
			.stageFlags = VK_SHADER_STAGE_ALL,
			.pImmutableSamplers = nullptr
		}
	};
	
	VkDescriptorBindingFlags flags[3] = {bflags, bflags, bflags};

	VkDescriptorSetLayoutBindingFlagsCreateInfo bflag_ci {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
		.pNext = nullptr,
		.bindingCount = 3u,
		.pBindingFlags = flags
	};

	VkDescriptorSetLayoutCreateInfo layout_ci {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.pNext = &bflag_ci,
		.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
		.bindingCount = 3u,
		.pBindings = bindings
	};
	
	vkCreateDescriptorSetLayout(gpu_context->device, &layout_ci, nullptr, &gpu_context->bindless_descriptor_layout);

	VkDescriptorPoolSize pool_sizes[3] = {	
	       	{
			.type = VK_DESCRIPTOR_TYPE_SAMPLER,
			.descriptorCount = max_bindless_samplers
		},	
		{
			.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
			.descriptorCount = max_bindless_textures
		},
		{
			.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
			.descriptorCount = max_bindless_textures
		}
	};

	VkDescriptorPoolCreateInfo pool_ci {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.pNext = nullptr,
		.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
		.maxSets = 1u,
		.poolSizeCount = 3u,
		.pPoolSizes = pool_sizes
	};
	vkCreateDescriptorPool(gpu_context->device, &pool_ci, nullptr, &gpu_context->bindless_descriptor_pool);

	VkDescriptorSetAllocateInfo alloc_info {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.pNext = nullptr,
		.descriptorPool = gpu_context->bindless_descriptor_pool,
		.descriptorSetCount = 1u,
		.pSetLayouts = &gpu_context->bindless_descriptor_layout
	};

	vkAllocateDescriptorSets(gpu_context->device, &alloc_info, &gpu_context->bindless_descriptor_set);
}

static void vulkan_setup_query()
{
	gpu_context->timestamp_pool = VK_NULL_HANDLE;
	
	const VkQueryPoolCreateInfo query_ci {
		.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.queryType = VK_QUERY_TYPE_TIMESTAMP,
		.queryCount = max_timestamps
	};

	auto query_result = vkCreateQueryPool(gpu_context->device, &query_ci, nullptr, &gpu_context->timestamp_pool);
	gpu_check_result(query_result, "vkCreateQueryPool");

	// Queries start uninitialized; reset them once so reads before the first write are valid.
	vkResetQueryPool(gpu_context->device, gpu_context->timestamp_pool, 0, max_timestamps);
}

static GPUTextureData gpu_create_texture_internal(const GPUTextureDesc& desc)
{
	VkImageCreateFlags img_flags{};
	if(desc.type == GPU_TEXTURE_CUBE)
		img_flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	else if(desc.type == GPU_TEXTURE_2D_ARRAY)
		img_flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;	

	VkImage handle;
	const VkImageCreateInfo image_ci {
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
	
	const VkPhysicalDeviceImageFormatInfo2 format_info {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
		.pNext = nullptr,
		.format = image_ci.format,
		.type = image_ci.imageType,
		.tiling = image_ci.tiling,
		.usage = image_ci.usage,
		.flags = image_ci.flags
	};

	VkImageFormatProperties2 format_props {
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
	if(mem_type == UINT32_MAX) {
		log_error("gpu_vulkan: failed to allocate texture memory: invalid memory heap");
		return {};
	}

	VkDeviceMemory memory;
	const VkMemoryAllocateInfo alloc {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.pNext = nullptr,
		.allocationSize = mem_req.size,
		.memoryTypeIndex = mem_type
	};

	status = vkAllocateMemory(gpu_context->device, &alloc, nullptr, &memory);
	gpu_check_result(status, "vkAllocateMemory");

	TracyAllocN(memory, alloc.allocationSize, heap_names[GPU_MEMORY_PRIVATE]);

	status = vkBindImageMemory(gpu_context->device, handle, memory, 0);
	gpu_check_result(status, "vkBindImageMemory");
	return {handle, memory, desc.dim, desc.format, 0};
}

static VkImageView get_or_create_image_view(GPUTextureData* tex, const GPUViewDesc& desc)
{
	auto view_desc_equal = [](const GPUViewDesc& lhs, const GPUViewDesc& rhs) -> bool
	{
		return lhs.type == rhs.type &&
		       lhs.format == rhs.format &&
		       lhs.base_mip == rhs.base_mip &&
		       lhs.mip_count == rhs.mip_count &&
		       lhs.base_layer == rhs.base_layer &&
		       lhs.layer_count == rhs.layer_count;
	};

	for(u32 i = 0; i < tex->view_count; i++) {
		if(view_desc_equal(tex->views[i].desc, desc))
			return tex->views[i].handle;
	}

	const VkImageViewCreateInfo view_ci {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.image = tex->handle,
		.viewType = image_view_type_to_vk(desc.type),
		.format = format_to_vk(desc.format),
		.components = {
			VK_COMPONENT_SWIZZLE_IDENTITY, 
			VK_COMPONENT_SWIZZLE_IDENTITY, 
			VK_COMPONENT_SWIZZLE_IDENTITY, 
			VK_COMPONENT_SWIZZLE_IDENTITY
		},
		.subresourceRange = {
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

	PENUMBRA_ASSERT(tex->view_count != max_tex_views); 
	tex->views[tex->view_count++] = {view, desc};
	return view;
}

static void gpu_create_sampler_internal(const GPUSamplerDesc& desc, u32 index)
{
	const VkSamplerCreateInfo sampler_ci {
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

	const VkDescriptorImageInfo info {
		.sampler = sampler,
		.imageView = VK_NULL_HANDLE
	};

	const VkWriteDescriptorSet ds_write {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.pNext = nullptr,	
		.dstSet = gpu_context->bindless_descriptor_set,
		.dstBinding = 0,
		.dstArrayElement = index,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
		.pImageInfo = &info,
		.pBufferInfo = nullptr,
		.pTexelBufferView = nullptr
	};	
	vkUpdateDescriptorSets(gpu_context->device, 1u, &ds_write, 0u, nullptr);	
	array_push(&gpu_context->samplers, sampler);
}

static GPUCommandBufferData& cmd_data(GPUCommandBuffer cmd)
{
	auto* allocator = pool_get(&gpu_context->command_allocators, cmd >> 32);

	const u32 offset = cmd & 0xFFFFu;
	PENUMBRA_ASSERT(offset < allocator->allocated);
	return allocator->records[offset];
}

static void init_default_resources()
{
	gpu_context->textures.slots[0].data = gpu_create_texture_internal({
	 	.dim = {1u, 1u, 1u}, 
		.format = GPU_FORMAT_RGBA8_UNORM,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_STORAGE
	});
	set_object_name(__builtin_bit_cast(u64, gpu_context->textures.slots[0].data.handle), VK_OBJECT_TYPE_IMAGE, "null_texture");

	auto view = get_or_create_image_view(&gpu_context->textures.slots[0].data, {.format = GPU_FORMAT_RGBA8_UNORM});
	write_texture_descriptor_heap(view, 1, 0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE); 
	write_texture_descriptor_heap(view, 2, 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE); 

	auto internal_alloc = gpu_create_command_allocator(GPU_QUEUE_GRAPHICS);
	auto cmd = gpu_record_commands(internal_alloc);

	VkImageMemoryBarrier2 barrier;
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
	barrier.pNext = nullptr;
	barrier.image = gpu_context->textures.slots[0].data.handle;
	barrier.subresourceRange = {
		format_to_vk_aspect(GPU_FORMAT_RGBA8_UNORM), 
		0,
		VK_REMAINING_MIP_LEVELS,
		0,
		VK_REMAINING_ARRAY_LAYERS
	};	

	barrier.srcStageMask = gpu_stage_to_vk(GPU_STAGE_NONE);
	barrier.dstStageMask = gpu_stage_to_vk(GPU_STAGE_ALL);
	barrier.oldLayout = texlayout_to_vk(GPU_TEXTURE_LAYOUT_UNDEFINED);
	barrier.newLayout = texlayout_to_vk(GPU_TEXTURE_LAYOUT_GENERAL);
	barrier.srcAccessMask = 0;
	barrier.dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

	const VkDependencyInfo dep {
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
	
	auto sync = gpu_submit(GPU_QUEUE_GRAPHICS, cmd);
	gpu_wait_queue(GPU_QUEUE_GRAPHICS, sync);
	gpu_destroy_command_allocator(internal_alloc);

	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_v = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_w = GPU_ADDRESS_MODE_REPEAT
	}, GPU_SAMPLER_LINEAR_REPEAT);
	
	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.address_mode_v = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.address_mode_w = GPU_ADDRESS_MODE_CLAMP_TO_EDGE
	}, GPU_SAMPLER_LINEAR_CLAMP);
	
	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_NEAREST,
		.min_filter = GPU_FILTER_NEAREST,
		.mip_filter = GPU_FILTER_NEAREST,
		.address_mode_u = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_v = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_w = GPU_ADDRESS_MODE_REPEAT
	}, GPU_SAMPLER_NEAREST_REPEAT);
	
	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_NEAREST,
		.min_filter = GPU_FILTER_NEAREST,
		.mip_filter = GPU_FILTER_NEAREST,
		.address_mode_u = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.address_mode_v = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.address_mode_w = GPU_ADDRESS_MODE_CLAMP_TO_EDGE
	}, GPU_SAMPLER_NEAREST_CLAMP);
	
	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_v = GPU_ADDRESS_MODE_REPEAT,
		.address_mode_w = GPU_ADDRESS_MODE_REPEAT,
		.max_anisotropy = 4.0f
	}, GPU_SAMPLER_ANISO_REPEAT);
	
	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.address_mode_v = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.address_mode_w = GPU_ADDRESS_MODE_CLAMP_TO_EDGE,
		.max_anisotropy = 4.0f
	}, GPU_SAMPLER_ANISO_CLAMP);
	
	gpu_create_sampler_internal({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_CLAMP_TO_BORDER,
		.address_mode_v = GPU_ADDRESS_MODE_CLAMP_TO_BORDER,
		.address_mode_w = GPU_ADDRESS_MODE_CLAMP_TO_BORDER,
		.compare_op = GPU_COMPARE_OP_LESS
	}, GPU_SAMPLER_SHADOW_COMPARE);
}

bool gpu_diag_queue_watermark(GPUQueue queue, u64& out) {
	if(!gpu_context || !gpu_context->device || queue <= GPU_QUEUE_INVALID || queue > GPU_QUEUE_TRANSFER)
		return false;

	auto result = vkGetSemaphoreCounterValue(gpu_context->device, gpu_context->queue_data[queue - 1].semaphore, &out);
	return result == VK_SUCCESS;
}

static VkDescriptorSetLayout shader_create_push_descriptor_set(const ShaderIR& info)
{
	const VkDescriptorSetLayoutBinding binding {
		.binding = 0,
		.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
		.descriptorCount = 1u,
		.stageFlags = shader_stage_to_vk_flags(GPUStage{info.stage[0] | info.stage[1]}),
		.pImmutableSamplers = nullptr
	};

	const VkDescriptorSetLayoutCreateInfo dsl_ci {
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

static GPUPipelineLayout shader_create_pipeline_layout(const ShaderIR& shader)
{
	VkDescriptorSetLayout ds_layouts[2];	

	VkDescriptorSetLayout pdsl_handle = VK_NULL_HANDLE;
	if(shader.cbuf_size) {
		ds_layouts[0] = shader_create_push_descriptor_set(shader);
		pdsl_handle = ds_layouts[0];
	} else {
		ds_layouts[0] = gpu_context->empty_descriptor_layout;
	}

	ds_layouts[1] = gpu_context->bindless_descriptor_layout;

	const VkPushConstantRange s_pconst {
		.stageFlags = shader_stage_to_vk_flags(GPUStage{shader.stage[0] | shader.stage[1]}),
		.offset = 0,
		.size = shader.pcb_size
	};

	const VkPipelineLayoutCreateInfo layout_ci {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.setLayoutCount = 2u,
		.pSetLayouts = ds_layouts,
		.pushConstantRangeCount = shader.pcb_size ? 1u : 0u,
		.pPushConstantRanges = shader.pcb_size ? &s_pconst : nullptr
	};

	VkPipelineLayout layout;
	auto result = vkCreatePipelineLayout(gpu_context->device, &layout_ci, nullptr, &layout);
	gpu_check_result(result, "vkCreatePipelineLayout");

	return {layout, pdsl_handle};
}

static const GPUPipelineData& bound_pipeline(GPUCommandBuffer cmd)
{
	const GPUPipeline bound = cmd_data(cmd).bound_pipe;
	return *pool_get(&gpu_context->pipelines, bound);
}

static VkSurfaceFormatKHR choose_swapchain_format(Slice<VkSurfaceFormatKHR> formats)
{
	for(const auto& format : formats) {
		if(format.format == VK_FORMAT_B8G8R8A8_SRGB &&
		   format.colorSpace == VK_COLORSPACE_SRGB_NONLINEAR_KHR)
			return format;
	}

	log_warn("gpu_vulkan: requested swapchain format BGRA8_SRGB unsupported, using fallback format");
	return formats[0];
}

static VkExtent2D find_swapchain_extent(const VkSurfaceCapabilitiesKHR& caps)
{
	VkExtent2D real_extent = caps.currentExtent;

	real_extent.width = u32_max(
		caps.minImageExtent.width, 
		u32_min(caps.maxImageExtent.width, real_extent.width)
	);

	real_extent.height = u32_max(
		caps.minImageExtent.height,
		u32_min(caps.maxImageExtent.height, real_extent.height)
	);

	return real_extent;
}

static u32 determine_image_count(const VkSurfaceCapabilitiesKHR& caps)
{
	u32 count = 2;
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

	auto scratch = scratch_get();

	u32 fmt_count = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &fmt_count, nullptr);
	auto formats = array_init<VkSurfaceFormatKHR>(scratch.arena, fmt_count);
	formats.len = fmt_count;
	vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &fmt_count, formats.data);
	
	u32 pmode_count = 0;
	vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &pmode_count, nullptr);
	auto present_modes = array_init<VkPresentModeKHR>(scratch.arena, pmode_count);
	present_modes.len = pmode_count;
	vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_context->phys_device, gpu_context->swapchain_surface, &pmode_count, present_modes.data);

	VkSurfaceFormatKHR format = choose_swapchain_format(formats);	
	VkExtent2D extent = find_swapchain_extent(capabilities);

	VkSwapchainCreateInfoKHR swapchain_ci {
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
	auto swapchain_images = array_init<VkImage>(scratch.arena, image_count);
	swapchain_images.len = image_count;
	vkGetSwapchainImagesKHR(gpu_context->device, gpu_context->swapchain, &image_count, swapchain_images.data);

	u32 swap_image_index = 0;
	for(auto img : swapchain_images) {
		array_push(&gpu_context->swapchain_textures, 
		pool_alloc(&gpu_context->textures, {
			img,
			VK_NULL_HANDLE,
			GPUExtent3D{extent.width, extent.height, 1u},
			GPU_FORMAT_BGRA8_SRGB
		}));

		auto oname = str_pushf(scratch.arena, "swapchain[%u]", swap_image_index++);	
		set_object_name(__builtin_bit_cast(u64, img), VK_OBJECT_TYPE_IMAGE, oname);
	}

	scratch_end(scratch);
}

static void gpu_cleanup_swapchain()
{
	for(auto tex : gpu_context->swapchain_textures) {
		auto* texture = pool_get(&gpu_context->textures, tex);
		for(u32 i = 0; i < texture->view_count; i++)
			vkDestroyImageView(gpu_context->device, texture->views[i].handle, nullptr);

		pool_free(&gpu_context->textures, tex);
	}
	gpu_context->swapchain_textures.len = 0;

	vkDestroySwapchainKHR(gpu_context->device, gpu_context->swapchain, nullptr);
}

void gpu_init(Arena* arena)
{
	arena_carve(&gpu_arena, arena, "gpu_vulkan", 8 * 1024 * 1024);

	gpu_context = arena_push<gpu_context_t>(&gpu_arena);
	gpu_context->queue_count = 0u;

	gpu_context->semaphores = array_init<VkSemaphore>(&gpu_arena, 16);
	gpu_context->samplers = array_init<VkSampler>(&gpu_arena, 16);
	gpu_context->swapchain_textures = array_init<GPUTexture>(&gpu_arena, 8);	
	
	vulkan_context_init();
	vulkan_setup_descriptor_heaps();
	vulkan_setup_query();

	gpu_context->pipelines = pool_init<GPUPipelineData>(&gpu_arena, 64);
	gpu_context->command_allocators = pool_init<GPUCommandAllocatorData>(&gpu_arena, 8);
	gpu_context->buffers = pool_init<GPUBuffer>(&gpu_arena, 128); 
	gpu_context->textures = pool_init<GPUTextureData>(&gpu_arena, 512);
	
	init_default_resources();
	
	gpu_diagnostics_init();
}

void gpu_shutdown()
{
	gpu_diagnostics_shutdown();

	if(gpu_context->swapchain != VK_NULL_HANDLE) {
		gpu_cleanup_swapchain();
		vkDestroySurfaceKHR(gpu_context->instance, gpu_context->swapchain_surface, nullptr);
	}
	
	for(auto res : gpu_context->samplers)
		vkDestroySampler(gpu_context->device, res, nullptr);

	for(auto res : gpu_context->semaphores)
		vkDestroySemaphore(gpu_context->device, res, nullptr);

	for(auto qd : gpu_context->queue_data)
		vkDestroySemaphore(gpu_context->device, qd.semaphore, nullptr);

	{
		auto& null_tex = gpu_context->textures.slots[0].data;
		for(u32 i = 0; i < null_tex.view_count; i++)
			vkDestroyImageView(gpu_context->device, null_tex.views[i].handle, nullptr);

		vkDestroyImage(gpu_context->device, null_tex.handle, nullptr);
		vkFreeMemory(gpu_context->device, null_tex.allocation, nullptr);
	}

	vkDestroyDescriptorPool(gpu_context->device, gpu_context->bindless_descriptor_pool, nullptr);
	vkDestroyDescriptorSetLayout(gpu_context->device, gpu_context->bindless_descriptor_layout, nullptr);

	vkDestroyDescriptorSetLayout(gpu_context->device, gpu_context->empty_descriptor_layout, nullptr);

	vkDestroyQueryPool(gpu_context->device, gpu_context->timestamp_pool, nullptr);

	vkDestroyDevice(gpu_context->device, nullptr);
	vkDestroyInstance(gpu_context->instance, nullptr);
}

GPUPointer gpu_allocate_memory(usize size, GPUMemoryHeap heap, GPUBufferUsage usage)
{
	u32 indices[3] = {
		gpu_context->queue_data[0].family,
		gpu_context->queue_data[1].family,
		gpu_context->queue_data[2].family
	};

	const VkBufferUsageFlags2CreateInfo usage_ci {
		.sType = VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO,
		.pNext = nullptr,
		.usage = decode_buffer_usage(usage) | VK_BUFFER_USAGE_2_SHADER_DEVICE_ADDRESS_BIT
	};

	const VkBufferCreateInfo buffer_ci {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.pNext = &usage_ci,
		.flags = 0,
		.size = size,
		.usage = 0,
		.sharingMode = gpu_context->queue_count > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
		.queueFamilyIndexCount = gpu_context->queue_count,
		.pQueueFamilyIndices = indices
	};

	VkBuffer buf;
	auto status = vkCreateBuffer(gpu_context->device, &buffer_ci, nullptr, &buf);
	gpu_check_result(status, "vkCreateBuffer");

	VkMemoryRequirements2 mem_req {
		.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
		.pNext = nullptr
	};

	const VkBufferMemoryRequirementsInfo2 req_info {
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2,
		.pNext = nullptr,
		.buffer = buf
	};

	vkGetBufferMemoryRequirements2(gpu_context->device, &req_info, &mem_req);
	auto mem_idx = get_memory_type(mem_req.memoryRequirements.memoryTypeBits, decode_memory_heap(heap));
	if(mem_idx == UINT32_MAX) {
		log_error("gpu_vulkan: failed to allocate memory: invalid memory heap");
		return {0, 0};
	}

	const VkMemoryAllocateFlagsInfo alloc_flags {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
		.pNext = nullptr,
		.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT
	};

	const VkMemoryAllocateInfo alloc_chain {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.pNext = &alloc_flags,
		.allocationSize = mem_req.memoryRequirements.size,
		.memoryTypeIndex = mem_idx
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

	return {pool_alloc(&gpu_context->buffers, {buf, mem, ptr, size, heap}), 0};
}

void gpu_free_memory(GPUPointer& ptr)
{
	auto* buffer = pool_get(&gpu_context->buffers, ptr.handle);

	TracyFreeN(buffer->allocation, heap_names[buffer->heap]);
	vkDestroyBuffer(gpu_context->device, buffer->handle, nullptr);
	vkFreeMemory(gpu_context->device, buffer->allocation, nullptr);

	pool_free(&gpu_context->buffers, ptr.handle);
}

GPUDevicePointer gpu_host_to_device_pointer(const GPUPointer& ptr)
{
	auto* buffer = pool_get(&gpu_context->buffers, ptr.handle);

	const VkBufferDeviceAddressInfo info {
		.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
		.pNext = nullptr,
		.buffer = buffer->handle
	};
	
	return vkGetBufferDeviceAddress(gpu_context->device, &info) + ptr.offset;
}

u8* gpu_map_memory(const GPUPointer& ptr)
{
	auto* buffer = pool_get(&gpu_context->buffers, ptr.handle);
	if(!buffer->mapped)
		return nullptr;

	return __builtin_bit_cast(u8*, buffer->mapped) + ptr.offset;
}

GPUTexture gpu_create_texture(const GPUTextureDesc& desc)
{
	return pool_alloc(&gpu_context->textures, gpu_create_texture_internal(desc));
}

void gpu_destroy_texture(GPUTexture handle)
{
	PENUMBRA_ASSERT(handle);
	auto* tex = pool_get(&gpu_context->textures, handle);

	for(u32 i = 0; i < tex->view_count; i++)
		vkDestroyImageView(gpu_context->device, tex->views[i].handle, nullptr);

	TracyFreeN(tex->allocation, heap_names[GPU_MEMORY_PRIVATE]);

	vkDestroyImage(gpu_context->device, tex->handle, nullptr);
	vkFreeMemory(gpu_context->device, tex->allocation, nullptr);

	pool_free(&gpu_context->textures, handle);
}

GPUTextureDescriptor gpu_texture_view_descriptor(GPUTexture tex, const GPUViewDesc& desc)
{
	auto view = get_or_create_image_view(pool_get(&gpu_context->textures, tex), desc);
	if(view == VK_NULL_HANDLE)
		return {0, 0, desc};

	auto dst = resource_heap_alloc(gpu_context->bindless_texture_heap);
	write_texture_descriptor_heap(view, 1, dst, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
	return {dst, 0, desc};
}

GPUTextureDescriptor gpu_rwtexture_view_descriptor(GPUTexture tex, const GPUViewDesc& desc) 
{
	auto view = get_or_create_image_view(pool_get(&gpu_context->textures, tex), desc);
	if(view == VK_NULL_HANDLE)
		return {0, 0, desc};

	auto dst = resource_heap_alloc(gpu_context->bindless_rwtexture_heap);
	write_texture_descriptor_heap(view, 2, dst, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
	return {dst, GPU_TEXTURE_DESCRIPTOR_RW, desc};
}

GPUSampler gpu_create_sampler(const GPUSamplerDesc& desc)
{
	auto index = resource_heap_alloc(gpu_context->bindless_sampler_heap);
	gpu_create_sampler_internal(desc, index);
	return GPUSampler{index};
}

void gpu_free_descriptor(GPUTextureDescriptor descriptor)
{
	bool is_rw = descriptor.flags & GPU_TEXTURE_DESCRIPTOR_RW;
	BindlessResourceHeap& heap = is_rw ? gpu_context->bindless_rwtexture_heap : gpu_context->bindless_texture_heap;
	resource_heap_free(heap, descriptor.handle);
}	

GPUCommandAllocator gpu_create_command_allocator(GPUQueue queue)
{
	PENUMBRA_ASSERT(queue > GPU_QUEUE_INVALID);

	u32 index = pool_alloc(&gpu_context->command_allocators);
	auto* allocator = pool_get(&gpu_context->command_allocators, index);

	const VkCommandPoolCreateInfo pool_ci {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.pNext = nullptr,
		.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
		.queueFamilyIndex = gpu_context->queue_data[queue - 1].family
	};

	auto result = vkCreateCommandPool(gpu_context->device, &pool_ci, nullptr, &allocator->pool);
	gpu_check_result(result, "vkCreateCommandPool");

	allocator->queue = queue;
	allocator->used = 0u;
	allocator->allocated = 0u;
	memset(allocator->records, 0, sizeof(GPUCommandBufferData) * max_command_buffers);

	return index;
}

void gpu_destroy_command_allocator(GPUCommandAllocator alloc)
{
	auto* allocator = pool_get(&gpu_context->command_allocators, alloc);
	vkDestroyCommandPool(gpu_context->device, allocator->pool, nullptr);
	pool_free(&gpu_context->command_allocators, alloc);
}

void gpu_reset_command_allocator(GPUCommandAllocator alloc)
{
	auto* allocator = pool_get(&gpu_context->command_allocators, alloc);

	auto result = vkResetCommandPool(gpu_context->device, allocator->pool, 0);
	gpu_check_result(result, "vkResetCommandPool");

	allocator->used = 0u;
}

GPUCommandBuffer gpu_record_commands(GPUCommandAllocator alloc)
{
	ZoneScoped;
	gpu_diag_check_stalls();

	auto* allocator = pool_get(&gpu_context->command_allocators, alloc);
	PENUMBRA_ASSERT(allocator->used <= max_command_buffers && "command allocator offset overflow");

	const VkCommandBufferBeginInfo begin_info {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.pNext = nullptr,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		.pInheritanceInfo = nullptr
	};

	if(allocator->used == allocator->allocated) {
		const VkCommandBufferAllocateInfo alloc_info {
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.pNext = nullptr,
			.commandPool = allocator->pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
			.commandBufferCount = 1
		};

		VkCommandBuffer cbuf;
		auto result = vkAllocateCommandBuffers(gpu_context->device, &alloc_info, &cbuf);
		gpu_check_result(result, "vkAllocateCommandBuffers");

		allocator->records[allocator->allocated++] = { .handle = cbuf };
	}

	auto& record = allocator->records[allocator->used];
	record = {
		.handle = record.handle,
		.bound_pipe = {},
		.wait_signal = { .object = {}, .value = 0, .stage = {} },
		.emit_signal = { .object = {}, .value = 0, .stage = {} },
		.label = {}
	};

	auto result = vkBeginCommandBuffer(record.handle, &begin_info);
	gpu_check_result(result, "vkBeginCommandBuffer");

	const GPUCommandBuffer cmd = ((u64)alloc << 32) | allocator->used;
	allocator->used++;
	return cmd;
}

u64 gpu_submit(GPUQueue queue, GPUCommandBuffer cmd)
{
	ZoneScoped;
	PENUMBRA_ASSERT(queue > GPU_QUEUE_INVALID);
	gpu_diag_check_stalls();

	auto* allocator = pool_get(&gpu_context->command_allocators, cmd >> 32);
	PENUMBRA_ASSERT(allocator->queue == queue && "command buffer was recorded on a different queue");
	
	auto& record = cmd_data(cmd);

	VkCommandBuffer cbuf = record.handle;
	vkEndCommandBuffer(cbuf);

	auto& qd = gpu_context->queue_data[queue - 1];
	++qd.timeline;

	VkSemaphoreSubmitInfo wait_signals[2];
	VkSemaphoreSubmitInfo emit_signals[2];
	u32 ws_count = 0u;
	u32 es_count = 1u;

	emit_signals[0] = {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		.pNext = nullptr,
		.semaphore = qd.semaphore,
		.value = qd.timeline,
		.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
		.deviceIndex = 0
	};

	if(record.wait_signal.object) {
		PENUMBRA_ASSERT(ws_count < 2 && "This command buffer is waiting on too many signals");
		wait_signals[ws_count++] = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
			.pNext = nullptr,
			.semaphore = gpu_context->semaphores[record.wait_signal.object - 1],
			.value = record.wait_signal.value,
			.stageMask = gpu_stage_to_vk(record.wait_signal.stage),
			.deviceIndex = 0
		};
	}

	if(record.emit_signal.object) {
		PENUMBRA_ASSERT(es_count < 2 && "This command buffer is emitting too many signals");
		emit_signals[es_count++] = {
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
			.pNext = nullptr,
			.semaphore = gpu_context->semaphores[record.emit_signal.object - 1],
			.value = record.emit_signal.value,
			.stageMask = gpu_stage_to_vk(record.emit_signal.stage),
			.deviceIndex = 0
		};
	}

	const VkCommandBufferSubmitInfo cmd_sub {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
		.pNext = nullptr,
		.commandBuffer = cbuf,
		.deviceMask = 0
	};

	const VkSubmitInfo2 batch {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
		.pNext = nullptr,
		.flags = 0,
		.waitSemaphoreInfoCount = ws_count,
		.pWaitSemaphoreInfos = ws_count > 0 ? wait_signals : nullptr,
		.commandBufferInfoCount = 1u,
		.pCommandBufferInfos = &cmd_sub,
		.signalSemaphoreInfoCount = es_count,
		.pSignalSemaphoreInfos = emit_signals
	};

	auto result = vkQueueSubmit2(qd.handle, 1u, &batch, nullptr);
	gpu_check_result(result, "vkQueueSubmit2");

	gpu_diag_record_submit(queue, qd.timeline, record.label);
	return qd.timeline;
}

void gpu_wait_queue(GPUQueue queue, u64 timeline)
{
	ZoneScoped;
	PENUMBRA_ASSERT(queue > GPU_QUEUE_INVALID);

	const VkSemaphoreWaitInfo wait {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
		.pNext = nullptr,
		.flags = 0,
		.semaphoreCount = 1u,
		.pSemaphores = &gpu_context->queue_data[queue - 1].semaphore,
		.pValues = &timeline
	};

	auto result = vkWaitSemaphores(gpu_context->device, &wait, sem_wait_timeout);
	if(result == VK_TIMEOUT) {
		u64 g_val = 0;
		gpu_diag_queue_watermark(queue, g_val);
		gpu_diag_report("%s queue wait timed out: timeline %llX not reached (queue completed %llX)",
			gpu_diag_queue_name(queue), timeline, g_val);
	}

	gpu_check_result(result, "vkWaitSemaphores");
}

void gpu_wait_idle() 
{
	ZoneScoped;
	auto result = vkDeviceWaitIdle(gpu_context->device);
	gpu_check_result(result, "vkDeviceWaitIdle");
}

void gpu_push_label(GPUCommandBuffer cmd, String name) 
{
	auto& record = cmd_data(cmd);

	if(!record.label)
		record.label = name;

	if(!vkCmdBeginDebugUtilsLabelEXT)
		return;

	auto scratch = scratch_get();
	const char* str = str_to_cstr(scratch.arena, name);

	const VkDebugUtilsLabelEXT label {
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
		.pNext = nullptr,
		.pLabelName = str,
		.color = {0.2f, 0.6f, 1.0f, 1.0f}
	};
	vkCmdBeginDebugUtilsLabelEXT(record.handle, &label);

	scratch_end(scratch);
}

void gpu_pop_label(GPUCommandBuffer cmd) 
{
	if(!vkCmdEndDebugUtilsLabelEXT)
		return;

	vkCmdEndDebugUtilsLabelEXT(cmd_data(cmd).handle);
}

void gpu_insert_label(GPUCommandBuffer cmd, String name) 
{
	if(!vkCmdInsertDebugUtilsLabelEXT)
		return;

	auto scratch = scratch_get();
	const char* str = str_to_cstr(scratch.arena, name);

	const VkDebugUtilsLabelEXT label {
		.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
		.pNext = nullptr,
		.pLabelName = str,
		.color = {0.2f, 0.6f, 1.0f, 1.0f}
	};
	vkCmdInsertDebugUtilsLabelEXT(cmd_data(cmd).handle, &label);

	scratch_end(scratch);
}

void gpu_set_texture_debug_name(GPUTexture tex, String name) 
{
	set_object_name(__builtin_bit_cast(u64, pool_get(&gpu_context->textures, tex)->handle), VK_OBJECT_TYPE_IMAGE, name);
}

void gpu_set_pipeline_debug_name(GPUPipeline pipe, String name)
{
	set_object_name(__builtin_bit_cast(u64, pool_get(&gpu_context->pipelines, pipe)->handle), VK_OBJECT_TYPE_PIPELINE, name);
}

void gpu_set_semaphore_debug_name(GPUSemaphore sem, String name)
{
	PENUMBRA_ASSERT(sem);
	set_object_name(__builtin_bit_cast(u64, gpu_context->semaphores[sem - 1]), VK_OBJECT_TYPE_SEMAPHORE, name);
}

void gpu_set_queue_debug_name(GPUQueue queue, String name)
{
	PENUMBRA_ASSERT(queue > GPU_QUEUE_INVALID);
	set_object_name(__builtin_bit_cast(u64, gpu_context->queue_data[queue - 1].handle), VK_OBJECT_TYPE_QUEUE, name);
}

GPUSemaphore gpu_create_semaphore(u64 initial_value, GPUSemaphoreType type)
{
	const VkSemaphoreTypeCreateInfo sem_type {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
		.pNext = nullptr,
		.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
		.initialValue = initial_value
	};

	VkSemaphoreCreateInfo sem_ci {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		.pNext = &sem_type
	};

	if(type == GPU_SEMAPHORE_BINARY)
		sem_ci.pNext = nullptr;

	VkSemaphore sem;
	auto result = vkCreateSemaphore(gpu_context->device, &sem_ci, nullptr, &sem);
	gpu_check_result(result, "vkCreateSemaphore");

	array_push(&gpu_context->semaphores, sem);
	return gpu_context->semaphores.len;
}

u64 gpu_semaphore_read_counter(GPUSemaphore handle)
{
	PENUMBRA_ASSERT(handle);
	auto sem = gpu_context->semaphores[handle - 1];

	u64 val = 0;
	auto result = vkGetSemaphoreCounterValue(gpu_context->device, sem, &val);
	gpu_check_result(result, "vkGetSemaphoreCounterValue");

	return val;
}

GPUPipeline gpu_create_compute_pipeline(const ShaderIR& shader)
{
	PENUMBRA_ASSERT(shader.spirv[0].len);
	
	auto [layout, pdsl_handle] = shader_create_pipeline_layout(shader);

	const VkShaderModuleCreateInfo sm_info {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.codeSize = shader.spirv[0].len * sizeof(u32),
		.pCode = shader.spirv[0].data
	};

	const VkComputePipelineCreateInfo pipeline_ci {
		.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.stage = {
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

	return pool_alloc(&gpu_context->pipelines, {
		pipe,
		layout,
		pdsl_handle,
		static_cast<u32>(shader.cbuf_size),
		static_cast<u32>(VK_SHADER_STAGE_COMPUTE_BIT),
		static_cast<u32>(shader.pcb_size),
		true
	});
}

static GPUPipeline internal_create_graphics_pipeline(const ShaderIR& shader, const GPURasterDesc& raster, bool is_mesh)
{
	auto [layout, pdsl_handle] = shader_create_pipeline_layout(shader);
	VkShaderModuleCreateInfo sm_info[max_shader_stages];
	VkPipelineShaderStageCreateInfo stages[max_shader_stages];
	
	u32 num_stages = 0;
	for(auto& stage : shader.spirv) {
		if(!stage.len)
			break;

		sm_info[num_stages] = {
			.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
			.pNext = nullptr,
			.flags = 0,
			.codeSize = stage.len * sizeof(u32),
			.pCode = stage.data
		};

		stages[num_stages] = {
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.pNext = &sm_info[num_stages],
			.flags = 0,
			.stage = shader_stage_to_vk(GPUStage{shader.stage[num_stages]}),
			.module = VK_NULL_HANDLE,
			.pName = "main",
			.pSpecializationInfo = nullptr
		};
		num_stages++;
	}

	const VkPipelineVertexInputStateCreateInfo vtxinput {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.vertexBindingDescriptionCount = 0,
		.vertexAttributeDescriptionCount = 0
	};

	const VkPipelineInputAssemblyStateCreateInfo inputasm {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.topology = raster_topology_to_vk(raster.topology),
		.primitiveRestartEnable = false
	};

	const VkPipelineDynamicStateCreateInfo dyn_st {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.dynamicStateCount = static_cast<u32>(dynamic_states.len),
		.pDynamicStates = dynamic_states.data
	};

	const VkPipelineTessellationStateCreateInfo tess_state {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.patchControlPoints = 1
	};

	const VkPipelineViewportStateCreateInfo viewport {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.viewportCount = 1,
		.scissorCount = 1
	};

	const VkPipelineRasterizationStateCreateInfo raster_state {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.rasterizerDiscardEnable = false,
		.polygonMode = raster_polymode_to_vk(raster.polymode),
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
		.depthBiasEnable = false,
		.lineWidth = 1.0f
	};

	const VkPipelineMultisampleStateCreateInfo multisample {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
		.sampleShadingEnable = false,
		.alphaToCoverageEnable = false,
		.alphaToOneEnable = false
	};

	const VkPipelineDepthStencilStateCreateInfo depthstencil {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.depthBoundsTestEnable = false,
		.stencilTestEnable = false
	};

	VkPipelineColorBlendAttachmentState blend_att[max_color_attachments];
	for(u32 i = 0; i < raster.color_targets.len; i++) {
		auto& att = blend_att[i];
		if(raster.blendstate == nullptr) {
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
	
	const VkPipelineColorBlendStateCreateInfo blend {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.logicOpEnable = false,
		.attachmentCount = static_cast<u32>(raster.color_targets.len),
		.pAttachments = blend_att
	};

	VkFormat color_formats[max_color_attachments];
	u32 num_color_formats = 0;
	for(auto fmt : raster.color_targets)
		color_formats[num_color_formats++] = format_to_vk(fmt);

	const VkPipelineRenderingCreateInfo dynamic_rendering {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
		.pNext = nullptr,
		.viewMask = 0,
		.colorAttachmentCount = num_color_formats,
		.pColorAttachmentFormats = color_formats, 
		.depthAttachmentFormat = format_to_vk(raster.depth_format),
		.stencilAttachmentFormat = VK_FORMAT_UNDEFINED
	};

	const VkGraphicsPipelineCreateInfo pipeline_ci {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.pNext = &dynamic_rendering,
		.flags = 0,
		.stageCount = num_stages,
		.pStages = stages,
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

	return pool_alloc(&gpu_context->pipelines, 
	{
		pipe,
		layout,
		pdsl_handle,
		static_cast<u32>(shader.cbuf_size),
		static_cast<u32>(shader_stage_to_vk_flags(GPUStage{shader.stage[0] | shader.stage[1]})),
		static_cast<u32>(shader.pcb_size),
		false
	});
}

GPUPipeline gpu_create_graphics_pipeline(const ShaderIR& shader, const GPURasterDesc& raster)
{
	return internal_create_graphics_pipeline(shader, raster, false);
}

GPUPipeline gpu_create_mesh_pipeline(const ShaderIR& shader, const GPURasterDesc& raster)
{
	return internal_create_graphics_pipeline(shader, raster, true);
}

void gpu_destroy_pipeline(GPUPipeline handle)
{
	auto* pipe = pool_get(&gpu_context->pipelines, handle);
	if(!pipe->handle)
		return;

	vkDestroyPipeline(gpu_context->device, pipe->handle, nullptr);
	vkDestroyPipelineLayout(gpu_context->device, pipe->layout, nullptr);

	if(pipe->pdsl)
		vkDestroyDescriptorSetLayout(gpu_context->device, pipe->pdsl, nullptr);

	pool_free(&gpu_context->pipelines, handle);
}

void gpu_mem_copy(GPUCommandBuffer cmd, const GPUPointer& src, const GPUPointer& dst, usize size)
{
	auto* src_buffer = pool_get(&gpu_context->buffers, src.handle);
	auto* dst_buffer = pool_get(&gpu_context->buffers, dst.handle);

	const VkBufferCopy region {
		.srcOffset = src.offset,
		.dstOffset = dst.offset,
		.size = size
	};

	vkCmdCopyBuffer(cmd_data(cmd).handle, src_buffer->handle, dst_buffer->handle, 1, &region);
}

void gpu_mem_clear(GPUCommandBuffer cmd, const GPUPointer& dst, usize size)
{
	auto* dst_buffer = pool_get(&gpu_context->buffers, dst.handle);
	vkCmdFillBuffer(cmd_data(cmd).handle, dst_buffer->handle, dst.offset, size, 0);
}

void gpu_copy_to_texture(GPUCommandBuffer cmd, const GPUPointer& src, GPUTexture dst, u32 mips, u32 layers)
{
	auto* src_buffer = pool_get(&gpu_context->buffers, src.handle);
	auto* dst_texture = pool_get(&gpu_context->textures, dst);

	VkBufferImageCopy region {
		.bufferOffset = src.offset,
		.imageSubresource = {
			.aspectMask = format_to_vk_aspect(dst_texture->format),
			.mipLevel = 0,
			.baseArrayLayer = 0,
			.layerCount = layers
		},
		.imageOffset = {0, 0, 0},
		.imageExtent = {dst_texture->size.x, dst_texture->size.y, dst_texture->size.z}
	};

	for(u32 i = 0; i < mips; i++) {
		if(i > 0) {
			region.bufferOffset += gpu_format_size(dst_texture->format, region.imageExtent.width, region.imageExtent.height, region.imageExtent.depth) * layers;
			region.imageSubresource.mipLevel = i;
			region.imageExtent.width = region.imageExtent.width > 1 ? region.imageExtent.width / 2 : 1u;
			region.imageExtent.height = region.imageExtent.height > 1 ? region.imageExtent.height / 2 : 1u;
			region.imageExtent.depth = region.imageExtent.depth > 1 ? region.imageExtent.depth / 2 : 1u;
		}

		vkCmdCopyBufferToImage(
			cmd_data(cmd).handle,
			src_buffer->handle,
			dst_texture->handle,
			VK_IMAGE_LAYOUT_GENERAL,
			1u,
			&region
		);
	}
}

void gpu_copy_from_texture(GPUCommandBuffer cmd, GPUTexture src, const GPUPointer& dst, u32 mips, u32 layers)
{
	auto* src_texture = pool_get(&gpu_context->textures, src);
	auto* dst_buffer = pool_get(&gpu_context->buffers, dst.handle);

	VkBufferImageCopy region {
		.bufferOffset = dst.offset,
		.imageSubresource = {
			.aspectMask = format_to_vk_aspect(src_texture->format),
			.mipLevel = 0,
			.baseArrayLayer = 0,
			.layerCount = layers
		},
		.imageOffset = {0, 0, 0},
		.imageExtent = {src_texture->size.x, src_texture->size.y, src_texture->size.z}
	};

	for(u32 i = 0; i < mips; i++) {
		if(i > 0) {
			region.bufferOffset += gpu_format_size(src_texture->format, region.imageExtent.width, region.imageExtent.height, region.imageExtent.depth) * layers;
			region.imageSubresource.mipLevel = i;
			region.imageExtent.width = region.imageExtent.width > 1 ? region.imageExtent.width / 2 : 1u;
			region.imageExtent.height = region.imageExtent.height > 1 ? region.imageExtent.height / 2 : 1u;
			region.imageExtent.depth = region.imageExtent.depth > 1 ? region.imageExtent.depth / 2 : 1u;
		}

		vkCmdCopyImageToBuffer(
			cmd_data(cmd).handle,
			src_texture->handle,
			VK_IMAGE_LAYOUT_GENERAL,
			dst_buffer->handle,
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

	if(hazards == GPU_HAZARD_NONE || hazards & GPU_HAZARD_MEMORY) {
		barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
	}

	if(hazards & GPU_HAZARD_INDIRECT_ARGS) {
		barrier.srcAccessMask |= VK_ACCESS_2_SHADER_WRITE_BIT;
		barrier.dstAccessMask |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
	}

	if(hazards & GPU_HAZARD_DEPTH_STENCIL) {
		barrier.srcAccessMask |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		barrier.dstAccessMask |= (VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
	}

	const VkDependencyInfo dep {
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
	auto* texture = pool_get(&gpu_context->textures, tex);

	VkImageMemoryBarrier2 barrier;
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
	barrier.pNext = nullptr;
	barrier.image = texture->handle;
	barrier.subresourceRange = {
		format_to_vk_aspect(texture->format), 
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

	const VkDependencyInfo dep {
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
	PENUMBRA_ASSERT(!record.wait_signal.object && "Command buffer already waiting on signal");
	record.wait_signal = {
		sem,
		timeline,
		dst_stage
	};
}

void gpu_emit_signal(GPUCommandBuffer cmd, GPUStage src_stage, GPUSemaphore sem, u64 timeline)
{
	PENUMBRA_ASSERT(sem);
	auto& record = cmd_data(cmd);
	PENUMBRA_ASSERT(!record.emit_signal.object && "Command buffer already emitting signal");
	record.emit_signal = {
		sem,
		timeline, 
		src_stage
	};
}

void gpu_reset_timestamps(GPUCommandBuffer cmd, u32 first, u32 count)
{
	PENUMBRA_ASSERT(first + count < max_timestamps);

	u64 end = max_timestamps;
	if(count != ~0u) {
		u64 off = (u64)first + count;
		end = off < max_timestamps ? off : max_timestamps;
	}

	if(end <= first)
		return;

	vkCmdResetQueryPool(cmd_data(cmd).handle, gpu_context->timestamp_pool, first, (u32)(end - first));
}

void gpu_write_timestamp(GPUCommandBuffer cmd, GPUTimestamp slot, GPUStage stage)
{
	PENUMBRA_ASSERT(slot < max_timestamps);

	auto stage_flags = gpu_stage_to_vk(stage);
	PENUMBRA_ASSERT(stage_flags && "gpu_write_timestamp requires a nonzero stage");

	vkCmdWriteTimestamp2(cmd_data(cmd).handle, stage_flags, gpu_context->timestamp_pool, slot);
}

bool gpu_read_timestamp(GPUTimestamp slot, u64& ns)
{
	PENUMBRA_ASSERT(slot < max_timestamps);

	if(!gpu_context->timestamp_mask)
		return false;

	u64 ticks = 0;
	auto result = vkGetQueryPoolResults(gpu_context->device, gpu_context->timestamp_pool, slot, 1u, sizeof(u64), &ticks, sizeof(u64), VK_QUERY_RESULT_64_BIT);
	if(result == VK_NOT_READY)
		return false;

	gpu_check_result(result, "vkGetQueryPoolResults");

	ticks &= gpu_context->timestamp_mask;
	ns = static_cast<u64>(static_cast<f64>(ticks) * static_cast<f64>(gpu_context->timestamp_period));
	return true;
}

bool gpu_read_timestamp(GPUTimestamp slot, u64& ns, u32& available)
{
	PENUMBRA_ASSERT(slot < max_timestamps);
	available = 0;

	if(!gpu_context->timestamp_mask)
		return true;

	u64 data[2];
	auto result = vkGetQueryPoolResults(gpu_context->device, gpu_context->timestamp_pool, slot, 1u,
		sizeof(u64) * 2, &data[0], sizeof(u64) * 2, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);

	if(result == VK_NOT_READY)
		return true;

	if(result != VK_SUCCESS)
		return false;

	available = static_cast<u32>(data[1]);
	if(available)
	{
		const u64 ticks = data[0] & gpu_context->timestamp_mask;
		ns = static_cast<u64>(static_cast<f64>(ticks) * static_cast<f64>(gpu_context->timestamp_period));
	}

	return true;
}

void gpu_set_pipeline(GPUCommandBuffer cmd, GPUPipeline pipe)
{
	auto& record = cmd_data(cmd);
	auto cb = record.handle;
	record.bound_pipe = pipe;

	auto* pipeline = pool_get(&gpu_context->pipelines, pipe);

	auto bindpoint = pipeline->is_compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
	vkCmdBindPipeline(cb, bindpoint, pipeline->handle);

	vkCmdBindDescriptorSets(cb, bindpoint, pipeline->layout, 1u, 1u, &gpu_context->bindless_descriptor_set, 0u, nullptr);
}

void gpu_set_depth_stencil_state(GPUCommandBuffer cmd, const GPUDepthStencilDesc& state)
{
	PENUMBRA_ASSERT(cmd_data(cmd).bound_pipe);
	auto cb = cmd_data(cmd).handle;

	vkCmdSetDepthCompareOp(cb, compare_op_to_vk(state.depth_test));
        vkCmdSetDepthTestEnable(cb, state.depth_mode > 0);
        vkCmdSetDepthWriteEnable(cb, (state.depth_mode & GPU_DEPTH_WRITE) ? true : false);
        vkCmdSetDepthClampEnableEXT(cb, (state.depth_mode & GPU_DEPTH_CLAMP) ? true : false);
}

void gpu_write_cbuffer_descriptor(GPUCommandBuffer cmd, const GPUPointer& cbuffer)
{
	const auto& pipe = bound_pipeline(cmd);
	PENUMBRA_ASSERT(pipe.pdsl);

	const VkDescriptorBufferInfo cbuffer_info {
		.buffer = pool_get(&gpu_context->buffers, cbuffer.handle)->handle,
		.offset = cbuffer.offset,
		.range = VK_WHOLE_SIZE
	};

	const VkWriteDescriptorSet ds_write {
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

void gpu_dispatch(GPUCommandBuffer cmd, void* data, GPUExtent3D dim)
{
	const auto& pipe = bound_pipeline(cmd);
	PENUMBRA_ASSERT(pipe.is_compute);
	auto cb = cmd_data(cmd).handle;
   
	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDispatch(cb, dim.x, dim.y, dim.z);
}

void gpu_dispatch_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& dim)
{
	const auto& pipe = bound_pipeline(cmd);
	PENUMBRA_ASSERT(pipe.is_compute);
	auto cb = cmd_data(cmd).handle;
	auto* buffer = pool_get(&gpu_context->buffers, dim.handle);

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);


	vkCmdDispatchIndirect(cb, buffer->handle, dim.offset);
}

void gpu_begin_renderpass(GPUCommandBuffer cmd, const GPURenderPassDesc& rp)
{
	VkRenderingAttachmentInfo attachments[max_color_attachments];
	u32 att_count = 0;

	u32 w = 0;
	u32 h = 0;

	for(const auto& att : rp.color_targets) {
		PENUMBRA_ASSERT(att_count < max_color_attachments && "render pass has too many color attachments!");
		if(!att.texture)
			continue;

		auto& new_att = attachments[att_count++];

		new_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		new_att.pNext = nullptr;
		
		auto view = att.view;
		auto* tex = pool_get(&gpu_context->textures, att.texture);
		if(view.format == GPU_FORMAT_UNDEFINED)
			view.format = tex->format;

		if((w && w != tex->size.w) || (h && h != tex->size.h))
			log_warn("gpu_begin_renderpass: mismatched attachment sizes %ux%u != %ux%u", w, h, tex->size.w, tex->size.h); 

		w = tex->size.w;
		h = tex->size.h;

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
	if(rp.depth_target.texture) {
		auto view = rp.depth_target.view;
		auto* tex = pool_get(&gpu_context->textures, rp.depth_target.texture);
		if(view.format == GPU_FORMAT_UNDEFINED)
			view.format = tex->format;

		depth_view = get_or_create_image_view(tex, view);
		
		if((w && w != tex->size.w) || (h && h != tex->size.h))
			log_warn("gpu_begin_renderpass: mismatched attachment sizes %ux%u != %ux%u", w, h, tex->size.w, tex->size.h); 

		w = tex->size.w;
		h = tex->size.h;
	}

	VkRenderingAttachmentInfo depth {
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

	VkRect2D render_area = {
		{rp.render_area.x, rp.render_area.y},
		{rp.render_area.w, rp.render_area.h}
	};

	if(rp.render_area.w == 0)
		render_area.extent.width = w;
	if(rp.render_area.h == 0)
		render_area.extent.height = h;

	VkRenderingInfo render_info {
		.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
		.pNext = nullptr,
		.flags = 0,
		.renderArea = render_area, 
		.layerCount = 1,
		.viewMask = 0,
		.colorAttachmentCount = att_count,
		.pColorAttachments = attachments,
		.pDepthAttachment = (depth.imageView != VK_NULL_HANDLE) ? &depth : nullptr,
		.pStencilAttachment = nullptr
	};

	auto cb = cmd_data(cmd).handle;

	vkCmdBeginRendering(cb, &render_info);

	VkViewport viewport {
		static_cast<f32>(render_area.offset.x),
		static_cast<f32>(render_area.offset.y),
		static_cast<f32>(render_area.extent.width), 
		static_cast<f32>(render_area.extent.height),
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

void gpu_set_scissor(GPUCommandBuffer cmd, GPURect2D scissor)
{
	VkRect2D vkscissor {
		{scissor.x, scissor.y},
		{scissor.w, scissor.h}
	};

	vkCmdSetScissor(cmd_data(cmd).handle, 0u, 1u, &vkscissor);
}

void gpu_set_cullmode(GPUCommandBuffer cmd, GPUCullMode mode)
{
	vkCmdSetCullMode(cmd_data(cmd).handle, raster_cullmode_to_vk(mode)); 
}

void gpu_bind_index_buffer(GPUCommandBuffer cmd, const GPUPointer& ibuf, GPUIndexType type)
{
	auto* buffer = pool_get(&gpu_context->buffers, ibuf.handle);
	vkCmdBindIndexBuffer(cmd_data(cmd).handle, buffer->handle, ibuf.offset, index_type_to_vk(type));	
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
	auto cb = cmd_data(cmd).handle;
	auto* ib = pool_get(&gpu_context->buffers, commands.handle);

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawIndirect(cb, ib->handle, commands.offset, draw_count, sizeof(GPUIndirectCommand));
}

void gpu_draw_indexed_indirect_count(GPUCommandBuffer cmd, void* data, const GPUPointer& commands, const GPUPointer& draw_count, u32 max_draw_count)
{
	const auto& pipe = bound_pipeline(cmd);
	auto cb = cmd_data(cmd).handle;
	auto* ib = pool_get(&gpu_context->buffers, commands.handle);
	auto* dcb = pool_get(&gpu_context->buffers, draw_count.handle);

	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawIndexedIndirectCount(cb, ib->handle, commands.offset, dcb->handle, draw_count.offset, max_draw_count, sizeof(GPUIndexedIndirectCommand));
}

void gpu_dispatch_mesh(GPUCommandBuffer cmd, void* data, GPUExtent3D dim)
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
	auto cb = cmd_data(cmd).handle;
	auto* ib = pool_get(&gpu_context->buffers, dim.handle);
	if(data && pipe.pconst_size)
		vkCmdPushConstants(cb, pipe.layout, pipe.pconst_stage, 0, pipe.pconst_size, data);

	vkCmdDrawMeshTasksIndirectEXT(cb, ib->handle, dim.offset, draw_count, sizeof(GPUExtent3D)); 
}

void gpu_swapchain_init(window_t wnd)
{
	if(!SDL_Vulkan_CreateSurface(reinterpret_cast<SDL_Window*>(wnd), gpu_context->instance, nullptr, &gpu_context->swapchain_surface)) {
		panic("gpu_vulkan: failed to create surface: %s", SDL_GetError());
	}

	gpu_context->swapchain_pmode = VK_PRESENT_MODE_IMMEDIATE_KHR; 
	gpu_create_swapchain();
	gpu_context->swapchain_dirty = false;
	gpu_context->acquire_timeouts = 0u;
}

GPUSwapchainImage gpu_swapchain_acquire_next(GPUSemaphore sem)
{
	ZoneScoped;
	u32 image_index{0};
	PENUMBRA_ASSERT(sem);

	for(;;) {
		auto result = vkAcquireNextImageKHR(
			gpu_context->device, 
			gpu_context->swapchain, 
			1000000000ull, 
			gpu_context->semaphores[sem - 1], 
			nullptr, 
			&image_index
		);
	
		if(result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) {
			gpu_context->current_swapchain_index = image_index;
			gpu_context->swapchain_dirty = (result == VK_SUBOPTIMAL_KHR);
			gpu_context->acquire_timeouts = 0;
			break;
		} else if(result == VK_ERROR_OUT_OF_DATE_KHR) {
			gpu_context->swapchain_dirty = true;
			gpu_wait_idle();
			gpu_cleanup_swapchain();
			gpu_create_swapchain();
			continue;
		} else if(result == VK_TIMEOUT) {
			if(++gpu_context->acquire_timeouts >= 3)
				gpu_diag_report("swapchain acquire stalled: %u consecutive timeouts (present queue not progressing)", gpu_context->acquire_timeouts);
			continue;
		}

		gpu_check_result(result, "vkAcquireNextImageKHR");
	}

	return {gpu_context->swapchain_textures[image_index], image_index, (u32)gpu_context->swapchain_textures.len};
}

void gpu_swapchain_present(GPUQueue queue, GPUSemaphore sem)
{
	ZoneScoped;
	PENUMBRA_ASSERT(queue > GPU_QUEUE_INVALID);
	PENUMBRA_ASSERT(sem);
	VkSemaphore present_sem = gpu_context->semaphores[sem - 1];

	VkPresentInfoKHR present_info {
		.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
		.pNext = nullptr,
		.waitSemaphoreCount = 1u,
		.pWaitSemaphores = &present_sem,
		.swapchainCount = 1u,
		.pSwapchains = &gpu_context->swapchain,
		.pImageIndices = &gpu_context->current_swapchain_index,
		.pResults = nullptr
	};
/*
static int frame_counter = 0;
if (++frame_counter == 150) { // Lock once frame 1 + all asset loads are done
    uintptr_t page = (uintptr_t)gpu_context->textures.slots.data & ~0xFFFULL;
    long r;
    asm volatile("syscall" : "=a"(r) : "a"(10), "D"(page), "S"(4096UL), "d"(1) : "rcx", "r11", "memory");
    PENUMBRA_ASSERT(r == 0);
}
*/
	auto result = vkQueuePresentKHR(gpu_context->queue_data[queue - 1].handle, &present_info);
	if(result == VK_ERROR_OUT_OF_DATE_KHR || gpu_context->swapchain_dirty) {
		gpu_wait_idle();
		gpu_cleanup_swapchain();
		gpu_create_swapchain();
		gpu_context->swapchain_dirty = false;
		return;
	}

	if(result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
		gpu_check_result(result, "vkQueuePresentKHR");

	if(result == VK_SUBOPTIMAL_KHR)
		log_warn("vkQueuePresentKHR returned %s", string_VkResult(result));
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
