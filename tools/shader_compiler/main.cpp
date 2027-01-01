#include "slang-com-ptr.h"
#include "slang.h"

#include <penumbra/gpu.h>
#include <penumbra/base.h>
#include <penumbra/format/shader.h>

#include <stdio.h>

using Slang::ComPtr;

struct CompileContext
{
	u32 cbuffer_stages = 0;
	u32 cbuffer_size = 0;
	u32 pconst_stages = 0;
	u32 pconst_size = 0;

	ComPtr<slang::IEntryPoint> stage_eps[3];
	ComPtr<slang::IComponentType> stage_pgms[3];
	ComPtr<slang::IBlob> stage_code[3];
	slang::IMetadata* stage_meta[3]{};
	u32 ep_types[3]{};
	u32 ep_count = 0;
};

void reflect_parameter(u32 space, size_t offset, slang::VariableLayoutReflection* param, slang::BindingType btype, CompileContext& ctx)
{
	(void)btype;
	auto ptype = param->getTypeLayout();
       	switch(ptype->getKind())
	{
	using enum slang::TypeReflection::Kind;
	case ConstantBuffer:
	{
		ptype = ptype->getElementTypeLayout();
		ctx.cbuffer_size = ptype->getSize();

		printf("ConstantBuffer<%s> size %u", ptype->getType()->getName(), ctx.cbuffer_size);
		break;
	}
	default:
		printf("Unsupported resource");
	}

	printf(" stages");

	auto pc = static_cast<SlangParameterCategory>(param->getCategoryByIndex(0));
	for(u32 i = 0; i < ctx.ep_count; i++)
	{
		bool is_used = false;
		ctx.stage_meta[i]->isParameterLocationUsed(pc, space, offset, is_used);
		if(is_used)
		{
			if(ctx.ep_types[i] == 0)
			{
				printf(" VS");
				ctx.cbuffer_stages |= penumbra::GPU_STAGE_VERTEX_SHADER;
			}
			else if(ctx.ep_types[i] == 1)
			{
				printf(" FS");
				ctx.cbuffer_stages |= penumbra::GPU_STAGE_FRAGMENT_SHADER;
			}
			else if(ctx.ep_types[i] == 2)
			{
				printf(" CS");
				ctx.cbuffer_stages |= penumbra::GPU_STAGE_COMPUTE;
			}
		}
	}	
}	

int main(int argc, const char** argv)
{
	if(argc < 3)
	{
		printf("Usage: shader_compiler [INPUT] [OUTPUT]\n");
		return 0;
	}

	ComPtr<slang::IGlobalSession> global_session;
	createGlobalSession(global_session.writeRef());

	slang::TargetDesc target_desc;
	target_desc.format = SLANG_SPIRV;
	target_desc.profile = global_session->findProfile("spirv_1_6");
	target_desc.forceGLSLScalarBufferLayout = true;

	slang::CompilerOptionEntry options[5] =
	{
		slang::CompilerOptionEntry 
		{
			slang::CompilerOptionName::MatrixLayoutRow,
			{slang::CompilerOptionValueKind::Int, 1, 0, nullptr, nullptr}
		},
		slang::CompilerOptionEntry 
		{
			slang::CompilerOptionName::Optimization,
			{slang::CompilerOptionValueKind::Int, 2, 0, nullptr, nullptr}
		},
		slang::CompilerOptionEntry
		{
			slang::CompilerOptionName::DebugInformation,
			{slang::CompilerOptionValueKind::Int, 2, 0, nullptr, nullptr}
		},
		slang::CompilerOptionEntry
		{
			slang::CompilerOptionName::Capability,
			{
				.kind = slang::CompilerOptionValueKind::String,
				.stringValue0 = "vk_mem_model"
			}
		},
		slang::CompilerOptionEntry
		{
			slang::CompilerOptionName::BindlessSpaceIndex,
			{slang::CompilerOptionValueKind::Int, 1, 0, nullptr, nullptr}
		}
	};


	ComPtr<slang::ISession> session;
	slang::SessionDesc session_desc
	{
		.targets = &target_desc,
		.targetCount = 1,
		.compilerOptionEntries = options,
		.compilerOptionEntryCount = 5
	};
	global_session->createSession(session_desc, session.writeRef());

	slang::IModule* slang_module = nullptr;
	ComPtr<slang::IBlob> diag_blob;
	slang_module = session->loadModule(argv[1], diag_blob.writeRef());
	if(diag_blob)
		printf("%s\n", reinterpret_cast<const char*>(diag_blob->getBufferPointer()));
	if(!slang_module)
		return 1;

	CompileContext ctx;

	auto check_stage = [slang_module, &session, &ctx](const char* entry, u32 eptype) -> bool
	{
		slang_module->findEntryPointByName(entry, ctx.stage_eps[ctx.ep_count].writeRef());
		if(!ctx.stage_eps[ctx.ep_count])
			return false;

		slang::IComponentType* component_types[] = {slang_module, ctx.stage_eps[ctx.ep_count]};

		ComPtr<slang::IBlob> pgm_diag;
		SlangResult result = session->createCompositeComponentType(component_types, 2, ctx.stage_pgms[ctx.ep_count].writeRef(), pgm_diag.writeRef());
		if(pgm_diag)
			printf("%s\n", reinterpret_cast<const char*>(pgm_diag->getBufferPointer()));
		
		if(result != 0)
			return false;
		
		ComPtr<slang::IBlob> spirv_diag;
		SlangResult spv_res = ctx.stage_pgms[ctx.ep_count]->getEntryPointCode(0, 0, ctx.stage_code[ctx.ep_count].writeRef(), spirv_diag.writeRef());
		if(spirv_diag)
			printf("%s\n", reinterpret_cast<const char*>(spirv_diag->getBufferPointer()));
		if(spv_res != 0)
			return false;

		ctx.stage_pgms[ctx.ep_count]->getEntryPointMetadata(0, 0, &ctx.stage_meta[ctx.ep_count]);
		ctx.ep_types[ctx.ep_count] = eptype;

		ctx.ep_count++;
		return true;
	};

	check_stage("vertexMain", 0);
	check_stage("fragmentMain", 1);
	check_stage("computeMain", 2);
	
	if(ctx.ep_count == 0)
	{
		printf("Shader has no valid entry points\n");
		return 1;
	}
	
	slang::ProgramLayout* pgm_layout = ctx.stage_pgms[0]->getLayout();
	printf("pgm has %u parameters\n", pgm_layout->getParameterCount());
	for(u32 i = 0; i < pgm_layout->getParameterCount(); i++)
	{
		auto param = pgm_layout->getParameterByIndex(i);
		if(param->getCategoryCount() == 0)
			continue; 

		auto category = static_cast<SlangParameterCategory>(param->getCategoryByIndex(0));
		auto index = param->getOffset(category);
		auto space = param->getBindingSpace(category);
		if(category == SLANG_PARAMETER_CATEGORY_SUB_ELEMENT_REGISTER_SPACE)
		{
			printf("parameter %u - %s is register space %llu \n", i, param->getName(), (unsigned long long)index);
			auto rs_typelayout = param->getTypeLayout();
			if(rs_typelayout->getKind() == slang::TypeReflection::Kind::ParameterBlock)
			{
				auto elem_typelayout = rs_typelayout->getElementTypeLayout();
				if(elem_typelayout->getKind() == slang::TypeReflection::Kind::Struct)
				{
					for(u32 field = 0; field < elem_typelayout->getFieldCount(); field++)
					{
						auto field_varlayout = elem_typelayout->getFieldByIndex(field);
						auto category = static_cast<SlangParameterCategory>(field_varlayout->getCategoryByIndex(0));
						auto binding = field_varlayout->getOffset(category);
						if(category == SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT)
						{

							printf("space %llu binding %llu - %s is ", (unsigned long long)index, (unsigned long long)binding, field_varlayout->getName());
							reflect_parameter(index, binding, field_varlayout, elem_typelayout->getBindingRangeType(field), ctx);
							printf("\n");
						}
						else
							printf("field %u is not descriptor\n", field);
					}	
				}
			}
			else
			{
				printf("invalid register space type\n");
			}

		}
		else if(category == SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT)
		{
			printf("space %llu binding %llu - %s is ", (unsigned long long)space, (unsigned long long)index, param->getName());
			reflect_parameter(space, index, param, pgm_layout->getGlobalParamsTypeLayout()->getBindingRangeType(i), ctx); 
			printf("\n");
		}	
		else if(category == SLANG_PARAMETER_CATEGORY_PUSH_CONSTANT_BUFFER)
		{
			auto ptype = param->getTypeLayout();
			auto size = ptype->getSize(category);

			if(ptype->getKind() == slang::TypeReflection::Kind::ConstantBuffer)
			{
				ptype = ptype->getElementTypeLayout();
				size = ptype->getSize();
			}

			printf("parameter %llu - %s is PushConstant<%s> size %llu\n", (unsigned long long)index, param->getName(), ptype->getType()->getName(), (unsigned long long)size);
			if(size > 64)
				printf("PushConstant larger than 64 bytes\n");

			const u32 size_u32 = static_cast<u32>(size);
			ctx.pconst_size = ctx.pconst_size > size_u32 ? ctx.pconst_size : size_u32;
			for(u32 ep = 0; ep < ctx.ep_count; ep++)
			{
				if(ctx.ep_types[ep] == 0)
					ctx.pconst_stages |= penumbra::GPU_STAGE_VERTEX_SHADER;
				else if(ctx.ep_types[ep] == 1)
					ctx.pconst_stages |= penumbra::GPU_STAGE_FRAGMENT_SHADER;
				else if(ctx.ep_types[ep] == 2)
					ctx.pconst_stages |= penumbra::GPU_STAGE_COMPUTE;
			}
		}
	}

	for(u32 ep = 0; ep < ctx.ep_count; ep++)
	{
		slang::EntryPointReflection* ep_layout = ctx.stage_pgms[ep]->getLayout()->getEntryPointByIndex(0);
		u32 accum_pcb_size = 0;
		for(u32 i = 0; i < ep_layout->getParameterCount(); i++)
		{
			auto param = ep_layout->getParameterByIndex(i);
			if(param->getCategoryCount() == 0)
				continue; 

			auto category = static_cast<SlangParameterCategory>(param->getCategoryByIndex(0));
			if(category == SLANG_PARAMETER_CATEGORY_PUSH_CONSTANT_BUFFER || category == SLANG_PARAMETER_CATEGORY_UNIFORM)
			{
				auto ptype = param->getTypeLayout();
				printf("entrypoint %u param %u - %s is PushConstant<%s> size %llu\n", ep, i, param->getName(), ptype->getType()->getName(), (unsigned long long)ptype->getSize(category));
				accum_pcb_size += static_cast<u32>(ptype->getSize(category));

			}	
		}	

		if(accum_pcb_size)
		{
			if(accum_pcb_size > 64)
				printf("PushConstant larger than 64 bytes\n");

			ctx.pconst_size = ctx.pconst_size > accum_pcb_size ? ctx.pconst_size : accum_pcb_size;
			if(ctx.ep_types[ep] == 0)
			{
				printf(" VS");
				ctx.pconst_stages |= penumbra::GPU_STAGE_VERTEX_SHADER;
			}
			else if(ctx.ep_types[ep] == 1)
			{
				printf(" FS");
				ctx.pconst_stages |= penumbra::GPU_STAGE_FRAGMENT_SHADER;
			}
			else if(ctx.ep_types[ep] == 2)
			{
				printf(" CS");
				ctx.pconst_stages |= penumbra::GPU_STAGE_COMPUTE;
			}
		}
	}
	
	{
	using namespace penumbra;

	FILE* out = fopen(argv[2], "wb");
	if(!out)
	{
		fprintf(stderr, "shader_compiler: failed to open %s for writing\n", argv[2]);
		return 1;
	}

	format::shader_meta meta{};
	meta.magic = format::shader_schema_magic;
	meta.version = format::shader_schema_version;
	meta.cbuf_size = ctx.cbuffer_size;
	meta.pcb_size = ctx.pconst_size;
	meta.stage0_bytes = 0;
	meta.stage1_bytes = 0;

	fseek(out, sizeof(format::shader_meta), SEEK_SET);

	for(u32 i = 0; i < ctx.ep_count; i++)
	{
		fwrite(ctx.stage_code[i]->getBufferPointer(), 1, ctx.stage_code[i]->getBufferSize(), out);
	}
	
	auto type_to_stage = [](u32 type) -> u32
	{
		switch(type) {
		case 0:
			return GPU_STAGE_VERTEX_SHADER;
		case 1:
			return GPU_STAGE_FRAGMENT_SHADER;
		case 2:
			return GPU_STAGE_COMPUTE;
		}

		return GPU_STAGE_NONE;
	};

	if(ctx.ep_count >= 1) {
		meta.stage0_type = type_to_stage(ctx.ep_types[0]);
		meta.stage0_bytes = ctx.stage_code[0]->getBufferSize();
	}

	if(ctx.ep_count >= 2) {
		meta.stage1_type = type_to_stage(ctx.ep_types[1]);
		meta.stage1_bytes = ctx.stage_code[1]->getBufferSize();
	}

	fseek(out, 0, SEEK_SET);
	fwrite(&meta, 1, sizeof(format::shader_meta), out);
	fclose(out);

	}	
	
	printf("compiled shader %s\n", argv[1]);

	return 0;
}
