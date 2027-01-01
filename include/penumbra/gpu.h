#pragma once 

#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/window.h>

namespace penumbra {

enum GPUMemoryHeap : u8 { GPU_MEMORY_HOST, GPU_MEMORY_PRIVATE, GPU_MEMORY_MAPPED, GPU_MEMORY_READBACK };
enum GPUBufferUsage : u8 { GPU_BUFFER_INVALID, GPU_BUFFER_STORAGE, GPU_BUFFER_UNIFORM, GPU_BUFFER_INDIRECT,
		      GPU_BUFFER_UPLOAD, GPU_BUFFER_VERTEX, GPU_BUFFER_INDEX };
enum GPUTextureType : u8 { GPU_TEXTURE_1D, GPU_TEXTURE_2D, GPU_TEXTURE_3D, GPU_TEXTURE_CUBE, GPU_TEXTURE_2D_ARRAY };
enum GPUFormat : u16 { GPU_FORMAT_UNDEFINED, GPU_FORMAT_R8_UNORM, GPU_FORMAT_RG8_UNORM, GPU_FORMAT_RGBA8_UNORM,
		GPU_FORMAT_RGBA8_SRGB, GPU_FORMAT_BGRA8_SRGB, GPU_FORMAT_RG16_SFLOAT, GPU_FORMAT_D16_UNORM, 
		GPU_FORMAT_D32_SFLOAT, GPU_FORMAT_R32_UINT, GPU_FORMAT_B10GR11_UFLOAT, GPU_FORMAT_RGBA16_SFLOAT, 
		GPU_FORMAT_RGB10A2_UNORM,
		GPU_FORMAT_BC4_UNORM, GPU_FORMAT_BC5_UNORM, GPU_FORMAT_BC6H_UFLOAT, GPU_FORMAT_BC7_UNORM, GPU_FORMAT_BC7_SRGB };
enum GPUTextureLayout : u8 { GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL, GPU_TEXTURE_LAYOUT_PRESENT };
enum GPUFilter : u8 { GPU_FILTER_NEAREST, GPU_FILTER_LINEAR };
enum GPUAddressMode : u8 { GPU_ADDRESS_MODE_REPEAT, GPU_ADDRESS_MODE_MIRRORED_REPEAT, GPU_ADDRESS_MODE_CLAMP_TO_EDGE, GPU_ADDRESS_MODE_CLAMP_TO_BORDER };
enum GPUCompareOP : u8 { GPU_COMPARE_OP_NONE, 
		    GPU_COMPARE_OP_NEVER, GPU_COMPARE_OP_LESS, 
		    GPU_COMPARE_OP_EQUAL, GPU_COMPARE_OP_LESS_EQUAL, 
		    GPU_COMPARE_OP_GREATER, GPU_COMPARE_OP_NOT_EQUAL, 
		    GPU_COMPARE_OP_GREATER_EQUAL, GPU_COMPARE_OP_ALWAYS };
enum GPUBlendOP : u8 { GPU_BLEND_OP_ADD, GPU_BLEND_OP_SUBTRACT, GPU_BLEND_OP_REV_SUBTRACT,
		  GPU_BLEND_OP_MIN, GPU_BLEND_OP_MAX };
enum GPUBlendFactor : u8 { GPU_BLEND_FACTOR_ZERO, GPU_BLEND_FACTOR_ONE, GPU_BLEND_FACTOR_SRC_COLOR,
		      GPU_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, GPU_BLEND_FACTOR_DST_COLOR,
		      GPU_BLEND_FACTOR_ONE_MINUS_DST_COLOR, GPU_BLEND_FACTOR_SRC_ALPHA,
		      GPU_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, GPU_BLEND_FACTOR_DST_ALPHA,
		      GPU_BLEND_FACTOR_ONE_MINUS_DST_ALPHA };
enum GPUTopology : u8 { GPU_TOPOLOGY_TRIANGLE_LIST, GPU_TOPOLOGY_TRIANGLE_STRIP, GPU_TOPOLOGY_LINE_LIST, GPU_TOPOLOGY_POINT_LIST };
enum GPUPolyMode : u8 { GPU_POLYMODE_FILL, GPU_POLYMODE_LINE, GPU_POLYMODE_POINT };
enum GPUCullMode : u8 { GPU_CULLMODE_NONE, GPU_CULLMODE_CCW, GPU_CULLMODE_CW, GPU_CULLMODE_ALL };
enum GPUQueue : u8 { GPU_QUEUE_INVALID, GPU_QUEUE_GRAPHICS, GPU_QUEUE_COMPUTE, GPU_QUEUE_TRANSFER };
enum GPUSemaphoreType : u8 { GPU_SEMAPHORE_TIMELINE, GPU_SEMAPHORE_BINARY };
enum GPULoadOP : u8 { GPU_LOAD_OP_LOAD, GPU_LOAD_OP_CLEAR, GPU_LOAD_OP_DONTCARE };
enum GPUStoreOP : u8 { GPU_STORE_OP_STORE, GPU_STORE_OP_DONTCARE };
enum GPUIndexType : u8 { GPU_INDEX_TYPE_U32, GPU_INDEX_TYPE_U16, GPU_INDEX_TYPE_U8 };
enum GPUPresentMode : u8 { GPU_PRESENT_MODE_FIFO, GPU_PRESENT_MODE_FIFO_RELAXED, GPU_PRESENT_MODE_IMMEDIATE };
enum GPUBakedSampler : u8 { GPU_SAMPLER_LINEAR_REPEAT, GPU_SAMPLER_LINEAR_CLAMP, GPU_SAMPLER_NEAREST_REPEAT, 
			    GPU_SAMPLER_NEAREST_CLAMP, GPU_SAMPLER_ANISO_REPEAT, GPU_SAMPLER_ANISO_CLAMP,
		 	    GPU_SAMPLER_SHADOW_COMPARE };	    

enum GPUTextureUsage : u32 {
	GPU_TEXTURE_INVALID = 0,
	GPU_TEXTURE_SAMPLED = 0x1,
	GPU_TEXTURE_STORAGE = 0x2,
	GPU_TEXTURE_COLOR_ATTACHMENT = 0x4,
	GPU_TEXTURE_DEPTH_STENCIL_ATTACHMENT = 0x8,
	GPU_TEXTURE_READBACK = 0x10
};

enum GPUTextureDescriptorFlags : u32 { 
	GPU_TEXTURE_DESCRIPTOR_RW = 0x1 
};

enum GPUDepthMode : u32  { 
	GPU_DEPTH_READ = 0x1, 
	GPU_DEPTH_WRITE = 0x2,
	GPU_DEPTH_CLAMP = 0x4	
};

enum GPUStage : u32 {
	GPU_STAGE_NONE 			= 0,
	GPU_STAGE_COMMAND_PROCESSOR 	= 0x1,	
	GPU_STAGE_VERTEX_SHADER 	= 0x2,
	GPU_STAGE_MESH_SHADER		= 0x4,
	GPU_STAGE_RASTER_DEPTH_OUTPUT 	= 0x8,
	GPU_STAGE_FRAGMENT_SHADER 	= 0x10,
	GPU_STAGE_RASTER_COLOR_OUTPUT 	= 0x20,
	GPU_STAGE_COMPUTE 		= 0x40,
	GPU_STAGE_TRANSFER 		= 0x80,
	GPU_STAGE_HOST			= 0x100,
	GPU_STAGE_ALL 			= 0x200
};

enum GPUHazard : u32 {
	GPU_HAZARD_NONE = 0,
	GPU_HAZARD_MEMORY = 0x1,
	GPU_HAZARD_INDIRECT_ARGS = 0x2,
	GPU_HAZARD_DEPTH_STENCIL = 0x4
};

constexpr u8 GPU_ALL_MIPS = 0xFF;
constexpr u16 GPU_ALL_LAYERS = 0xFFFF; 

using GPUDevicePointer = u64;
using GPUTexture = u32;
using GPUSampler = u32;
using GPUSemaphore = u32;
using GPUTimestamp = u32;
using GPUPipeline = u32;
using GPUCommandAllocator = u32;
using GPUCommandBuffer = u64;
using GPUExtent2D = Vec2u;
using GPUExtent3D = Vec3u;

struct GPUPointer {
	u64 handle;
	usize offset{0};

	constexpr GPUPointer operator+(usize off) const
	{
		return GPUPointer{handle, offset + off};
	}

	constexpr GPUPointer& operator+=(usize off)
	{
		offset += off;
		return *this;
	}
};

struct GPUTextureDesc {
	GPUTextureType type{GPU_TEXTURE_2D};
	GPUExtent3D dim{0u, 0u, 1u};
	u32 mip_count{1};
	u32 layer_count{1};
	u32 sample_count{1};
	GPUFormat format{GPU_FORMAT_UNDEFINED};
	GPUTextureUsage usage{GPU_TEXTURE_INVALID};
};

struct GPUViewDesc {
	GPUTextureType type{GPU_TEXTURE_2D};
	GPUFormat format{GPU_FORMAT_UNDEFINED};
	u8 base_mip{0};
	u8 mip_count{GPU_ALL_MIPS};
	u8 _pad{0};
	u16 base_layer{0};
	u16 layer_count{GPU_ALL_LAYERS};
};

struct GPUTextureDescriptor {
	u32 handle;
	u32 flags;
	GPUViewDesc desc;
};

struct GPUSamplerDesc {
	GPUFilter mag_filter;
	GPUFilter min_filter;
	GPUFilter mip_filter;
	GPUAddressMode address_mode_u;
	GPUAddressMode address_mode_v;
	GPUAddressMode address_mode_w;
	GPUCompareOP compare_op{GPU_COMPARE_OP_NONE};
	f32 max_anisotropy{0.0f};
};

struct ShaderIR {
	Slice<u32> spirv[2];
	u32 stage[2];
	u32 cbuf_size;
	u32 pcb_size;
};

struct GPUDepthStencilDesc {
	GPUDepthMode depth_mode{};
	GPUCompareOP depth_test{GPU_COMPARE_OP_ALWAYS};
};

struct GPUBlendDesc {
	GPUBlendOP color_op{GPU_BLEND_OP_ADD};
	GPUBlendFactor src_color_factor{GPU_BLEND_FACTOR_ONE};
	GPUBlendFactor dst_color_factor{GPU_BLEND_FACTOR_ZERO};
	GPUBlendOP alpha_op{GPU_BLEND_OP_ADD};
	GPUBlendFactor src_alpha_factor{GPU_BLEND_FACTOR_ONE};
	GPUBlendFactor dst_alpha_factor{GPU_BLEND_FACTOR_ZERO};
	u8 color_write_mask = 0xf;
};

struct GPURasterDesc {
	GPUTopology topology{GPU_TOPOLOGY_TRIANGLE_LIST};
	GPUPolyMode polymode{GPU_POLYMODE_FILL};
	GPUCullMode cull_mode{GPU_CULLMODE_NONE};
	Slice<const GPUFormat> color_targets{};
	GPUFormat depth_format{GPU_FORMAT_UNDEFINED};
	GPUBlendDesc* blendstate{nullptr};
};

struct GPURenderTarget {
	GPUTexture texture{0u};
	GPUViewDesc view{};
	GPULoadOP load_op{GPU_LOAD_OP_DONTCARE};
	GPUStoreOP store_op{GPU_STORE_OP_STORE};
	f32 clear{0.0f};
};

struct GPURect2D {
	s32 x{0};
	s32 y{0};
	u32 w{0};
	u32 h{0};
};

struct GPURenderPassDesc {
	GPURect2D render_area{0u};
	Slice<const GPURenderTarget> color_targets;
	GPURenderTarget depth_target{};
};

struct GPUIndirectCommand {
	u32 vertex_count;
	u32 instance_count;
	u32 base_vertex;
	u32 base_instance;
};
assert_size(GPUIndirectCommand, 16);

struct GPUIndexedIndirectCommand {
	u32 index_count;
	u32 instance_count;
	u32 index_offset;
	s32 vertex_offset;
	u32 instance_id;
};
assert_size(GPUIndexedIndirectCommand, 20);

struct GPUSwapchainImage {
	GPUTexture texture;
	u32 image_index;
	u32 image_count;
};

struct GPUProperties {
	String device_name;
	bool mesh_shader_support;
};

void gpu_init(Arena* arena);
void gpu_shutdown();

GPUPointer gpu_allocate_memory(usize size, GPUMemoryHeap heap = GPU_MEMORY_PRIVATE, GPUBufferUsage usage = GPU_BUFFER_STORAGE);
void gpu_free_memory(GPUPointer& ptr);
GPUDevicePointer gpu_host_to_device_pointer(const GPUPointer& ptr); 
u8* gpu_map_memory(const GPUPointer& ptr);

GPUTexture gpu_create_texture(const GPUTextureDesc& desc);
void gpu_destroy_texture(GPUTexture tex);
GPUTextureDescriptor gpu_texture_view_descriptor(GPUTexture tex, const GPUViewDesc& desc);
GPUTextureDescriptor gpu_rwtexture_view_descriptor(GPUTexture tex, const GPUViewDesc& desc);
void gpu_free_descriptor(GPUTextureDescriptor descriptor);
GPUSampler gpu_create_sampler(const GPUSamplerDesc& desc);

ShaderIR gpu_load_shader(Arena* arena, String path);
GPUPipeline gpu_create_compute_pipeline(const ShaderIR& shader);
GPUPipeline gpu_create_graphics_pipeline(const ShaderIR& shader, const GPURasterDesc& raster);
void gpu_destroy_pipeline(GPUPipeline pipe);

GPUCommandAllocator gpu_create_command_allocator(GPUQueue queue);
void gpu_destroy_command_allocator(GPUCommandAllocator alloc);
void gpu_reset_command_allocator(GPUCommandAllocator alloc);

GPUCommandBuffer gpu_record_commands(GPUCommandAllocator alloc);
u64 gpu_submit(GPUQueue queue, GPUCommandBuffer cmd);

void gpu_wait_queue(GPUQueue queue, u64 timeline);
void gpu_wait_idle();

GPUSemaphore gpu_create_semaphore(u64 initial_value, GPUSemaphoreType type = GPU_SEMAPHORE_TIMELINE);
u64 gpu_semaphore_read_counter(GPUSemaphore semaphore);

void gpu_mem_copy(GPUCommandBuffer cmd, const GPUPointer& src, const GPUPointer& dst, usize size);
void gpu_mem_clear(GPUCommandBuffer cmd, const GPUPointer& dst, usize size);
void gpu_copy_to_texture(GPUCommandBuffer cmd, const GPUPointer& src, GPUTexture dst, u32 mips = 1, u32 layers = 1);
void gpu_copy_from_texture(GPUCommandBuffer cmd, GPUTexture src, const GPUPointer& dst);

void gpu_barrier(GPUCommandBuffer cmd, GPUStage src, GPUStage dst, GPUHazard hazards = GPU_HAZARD_NONE);
void gpu_texture_layout_transition(GPUCommandBuffer cmd, GPUTexture tex, GPUStage src_stage, GPUStage dst_stage, GPUTextureLayout src_layout, GPUTextureLayout dst_layout, GPUQueue src_queue = GPU_QUEUE_INVALID, GPUQueue dst_queue = GPU_QUEUE_INVALID);
void gpu_wait_signal(GPUCommandBuffer cmd, GPUStage dst_stage, GPUSemaphore sem, u64 timeline);
void gpu_emit_signal(GPUCommandBuffer cmd, GPUStage src_stage, GPUSemaphore sem, u64 timeline);

void gpu_reset_timestamps(GPUCommandBuffer cmd, u32 first = 0, u32 count = ~0u);
void gpu_write_timestamp(GPUCommandBuffer cmd, GPUTimestamp slot, GPUStage stage = GPU_STAGE_ALL);
bool gpu_read_timestamp(GPUTimestamp slot, u64& ns);

bool gpu_read_timestamp(GPUTimestamp slot, u64& ns, u32& available);

void gpu_push_label(GPUCommandBuffer cmd, String name);
void gpu_pop_label(GPUCommandBuffer cmd);
void gpu_insert_label(GPUCommandBuffer cmd, String name);

void gpu_set_texture_debug_name(GPUTexture tex, String name);
void gpu_set_pipeline_debug_name(GPUPipeline pipe, String name);
void gpu_set_queue_debug_name(GPUQueue queue, String name);
void gpu_set_semaphore_debug_name(GPUSemaphore sem, String name);

using gpu_report_hook = void(*)(StringBuilder* sb);
void gpu_set_report_hook(gpu_report_hook hook);

void gpu_set_pipeline(GPUCommandBuffer cmd, GPUPipeline pipe);
void gpu_set_depth_stencil_state(GPUCommandBuffer cmd, const GPUDepthStencilDesc& state); 
void gpu_write_cbuffer_descriptor(GPUCommandBuffer cmd, const GPUPointer& cbuffer);

void gpu_dispatch(GPUCommandBuffer cmd, void* data, GPUExtent3D dim);
void gpu_dispatch_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& dim);

void gpu_begin_renderpass(GPUCommandBuffer cmd, const GPURenderPassDesc& rp);
void gpu_end_renderpass(GPUCommandBuffer cmd);

void gpu_set_scissor(GPUCommandBuffer cmd, GPURect2D scissor);
void gpu_set_cullmode(GPUCommandBuffer cmd, GPUCullMode mode);
void gpu_bind_index_buffer(GPUCommandBuffer cmd, const GPUPointer& buffer, GPUIndexType type);

void gpu_draw(GPUCommandBuffer cmd, void* data, u32 vertex_count, u32 instance_count, u32 base_vertex, u32 base_instance);
void gpu_draw_indexed(GPUCommandBuffer cmd, void* data, u32 index_count, u32 instance_count, u32 base_index, u32 base_vertex, u32 base_instance);
void gpu_draw_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& commands, u32 draw_count);
void gpu_draw_indexed_indirect_count(GPUCommandBuffer cmd, void* data, const GPUPointer& commands, const GPUPointer& draw_count, u32 max_draw_count);
void gpu_dispatch_mesh(GPUCommandBuffer cmd, void* data, GPUExtent3D dim);
void gpu_dispatch_mesh_indirect(GPUCommandBuffer cmd, void* data, const GPUPointer& dim);

void gpu_swapchain_init(window_t wnd);
GPUSwapchainImage gpu_swapchain_acquire_next(GPUSemaphore sem);
void gpu_swapchain_present(GPUQueue queue, GPUSemaphore sem);
bool gpu_swapchain_set_present_mode(GPUPresentMode mode);
const GPUProperties& gpu_get_properties();

constexpr GPUTextureUsage operator|(GPUTextureUsage lhs, GPUTextureUsage rhs)
{
	return static_cast<GPUTextureUsage>(static_cast<u32>(lhs) | static_cast<u32>(rhs));
}

constexpr GPUDepthMode operator|(GPUDepthMode lhs, GPUDepthMode rhs)
{
	return static_cast<GPUDepthMode>(static_cast<u32>(lhs) | static_cast<u32>(rhs));
}

constexpr GPUStage operator|(GPUStage lhs, GPUStage rhs)
{
	return static_cast<GPUStage>(static_cast<u32>(lhs) | static_cast<u32>(rhs));
}

constexpr GPUHazard operator|(GPUHazard lhs, GPUHazard rhs)
{
	return static_cast<GPUHazard>(static_cast<u32>(lhs) | static_cast<u32>(rhs));
}

constexpr u32 gpu_format_blockdim(GPUFormat fmt)
{
	switch(fmt) {
	case GPU_FORMAT_BC4_UNORM:
	case GPU_FORMAT_BC5_UNORM:
	case GPU_FORMAT_BC6H_UFLOAT:
	case GPU_FORMAT_BC7_UNORM:
	case GPU_FORMAT_BC7_SRGB:
		return 4u;
	default:
		return 1u;
	}
}

constexpr u32 gpu_format_blocksize(GPUFormat fmt)
{
	switch(fmt) {
	case GPU_FORMAT_BC4_UNORM:
		return 8u;
	case GPU_FORMAT_BC5_UNORM:
	case GPU_FORMAT_BC6H_UFLOAT:
	case GPU_FORMAT_BC7_UNORM:
	case GPU_FORMAT_BC7_SRGB:
		return 16u;
	case GPU_FORMAT_RGBA16_SFLOAT:
		return 8u;
	case GPU_FORMAT_D32_SFLOAT:
	case GPU_FORMAT_R32_UINT:
	case GPU_FORMAT_RG16_SFLOAT:
	case GPU_FORMAT_RGBA8_SRGB:
	case GPU_FORMAT_RGBA8_UNORM:
	case GPU_FORMAT_BGRA8_SRGB:
	case GPU_FORMAT_B10GR11_UFLOAT:
	case GPU_FORMAT_RGB10A2_UNORM:
		return 4u;
	case GPU_FORMAT_D16_UNORM:
	case GPU_FORMAT_RG8_UNORM:
		return 2u;
	default:
		return 1u;
	}
}

constexpr usize gpu_format_size(GPUFormat fmt, u32 w, u32 h, u32 d)
{
	// Block-compressed formats use 4x4x1 blocks; dimensions are rounded up to whole blocks.
	u32 bdim = gpu_format_blockdim(fmt);
	w = u32_max((w + bdim - 1u) / bdim, 1u);
	h = u32_max((h + bdim - 1u) / bdim, 1u);
	d = u32_max(d, 1u);
	
	return w * h * d * gpu_format_blocksize(fmt);
}

}
