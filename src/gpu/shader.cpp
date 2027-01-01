#include <penumbra/gpu.h>
#include <penumbra/vfs.h>
#include <penumbra/base.h>
#include <penumbra/format/shader.h>

namespace penumbra
{

ShaderIR gpu_load_shader(Arena* arena, String path)
{
	vfs_slice shader_file = vfs_open(path);
	if(!shader_file.data)
		panic("gpu: could not open shader " STR_PRI, STR_FMT(path));

	const auto* meta = (const format::shader_meta*)shader_file.data;
	if(meta->magic != format::shader_schema_magic || meta->version != format::shader_schema_version)
		panic("gpu: invalid shader " STR_PRI, STR_FMT(path));

	ShaderIR ir{};
	ir.stage[0] = meta->stage0_type;
	ir.stage[1] = meta->stage1_type;
	ir.cbuf_size = meta->cbuf_size;
	ir.pcb_size = meta->pcb_size;
	if(meta->stage0_bytes) {
		ir.spirv[0] = arena_push_slice<u32>(arena, meta->stage0_bytes / sizeof(u32));
		memcpy(ir.spirv[0].data, shader_file.data + sizeof(format::shader_meta), meta->stage0_bytes); 
	}

	if(meta->stage1_bytes) {
		ir.spirv[1] = arena_push_slice<u32>(arena, meta->stage1_bytes / sizeof(u32));
		memcpy(ir.spirv[1].data, shader_file.data + sizeof(format::shader_meta) + meta->stage0_bytes, meta->stage1_bytes);
	}

	vfs_close(shader_file);
	return ir;
}

}
