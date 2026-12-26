if(NOT DEFINED SHADER_COMPILER OR NOT DEFINED VFS_PACKER OR NOT DEFINED SHADER_DIR OR NOT DEFINED STAGE_DIR OR NOT DEFINED OUTPUT_PKG)
	message(FATAL_ERROR "PackageShaders.cmake requires SHADER_COMPILER, VFS_PACKER, SHADER_DIR, STAGE_DIR and OUTPUT_PKG")
endif()

file(GLOB shader_sources "${SHADER_DIR}/*.slang")
list(SORT shader_sources)

file(REMOVE_RECURSE "${STAGE_DIR}")
file(MAKE_DIRECTORY "${STAGE_DIR}/shaders")

set(compiled_count 0)
foreach(source IN LISTS shader_sources)
	file(READ "${source}" shader_text)
	if(NOT shader_text MATCHES "(^|[^A-Za-z0-9_])(vertexMain|fragmentMain|computeMain)([^A-Za-z0-9_]|$)")
		continue()
	endif()

	get_filename_component(shader_name "${source}" NAME_WE)
	set(shader_output "${STAGE_DIR}/shaders/${shader_name}")

	execute_process(
		COMMAND "${SHADER_COMPILER}" "${source}" "${shader_output}"
		RESULT_VARIABLE compile_result
		OUTPUT_VARIABLE compile_stdout
		ERROR_VARIABLE compile_stderr
	)
	if(NOT compile_result STREQUAL "0")
		message(FATAL_ERROR "Failed to compile shader ${source}:\n${compile_stdout}${compile_stderr}")
	endif()

	math(EXPR compiled_count "${compiled_count} + 1")
endforeach()

if(compiled_count EQUAL 0)
	message(FATAL_ERROR "No shader sources with entry points found in ${SHADER_DIR}")
endif()

get_filename_component(output_dir "${OUTPUT_PKG}" DIRECTORY)
file(MAKE_DIRECTORY "${output_dir}")

execute_process(
	COMMAND "${VFS_PACKER}" "${STAGE_DIR}" "${OUTPUT_PKG}"
	RESULT_VARIABLE pack_result
	OUTPUT_VARIABLE pack_stdout
	ERROR_VARIABLE pack_stderr
)
if(NOT pack_result STREQUAL "0")
	message(FATAL_ERROR "Failed to pack ${OUTPUT_PKG}:\n${pack_stdout}${pack_stderr}")
endif()

file(REMOVE_RECURSE "${STAGE_DIR}")
message(STATUS "Packed ${compiled_count} shaders into ${OUTPUT_PKG}")
