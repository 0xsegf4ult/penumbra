find_package(slang)

set(PENUMBRA_BUILD_SHADER_COMPILER ON)

if(slang_FOUND)
	if(${slang_VERSION} VERSION_LESS "2026.2.2")
		message("Minimum required slang version is 2026.2.2"
			"Found ${slang_VERSION}"
			"Shader compiler will not be built"
		)
		set(PENUMBRA_BUILD_SHADER_COMPILER OFF)
	endif()
else()
	message("Could not find slang package" 
		"Shader compiler will not be built")
	set(PENUMBRA_BUILD_SHADER_COMPILER OFF)
endif()


if(PENUMBRA_BUILD_SHADER_COMPILER)
	add_subdirectory("shader_compiler")
endif()

add_subdirectory("packer")

if(PENUMBRA_BUILD_TOOLS)
	add_subdirectory("asset_baker")
	add_subdirectory("ibl_converter")
	add_subdirectory("world_import")
endif()

if(TARGET shader_compiler)
	file(GLOB PENUMBRA_SHADER_SOURCES CONFIGURE_DEPENDS
		"${PROJECT_SOURCE_DIR}/data/shaders/*.slang"
	)
	set(PENUMBRA_ENGINE_PKG "${CMAKE_SOURCE_DIR}/bin/engine.pkg")

	add_custom_command(
		OUTPUT "${PENUMBRA_ENGINE_PKG}"
		COMMAND
			"${CMAKE_COMMAND}"
			"-DSHADER_COMPILER=$<TARGET_FILE:shader_compiler>"
			"-DVFS_PACKER=$<TARGET_FILE:vfs_packer>"
			"-DSHADER_DIR=${PROJECT_SOURCE_DIR}/data/shaders"
			"-DSTAGE_DIR=${CMAKE_BINARY_DIR}/engine_vfs"
			"-DOUTPUT_PKG=${PENUMBRA_ENGINE_PKG}"
			-P "${PROJECT_SOURCE_DIR}/cmake/PackageShaders.cmake"
		DEPENDS
			${PENUMBRA_SHADER_SOURCES}
			"${PROJECT_SOURCE_DIR}/cmake/PackageShaders.cmake"
			shader_compiler
			vfs_packer
		COMMENT "Packaging shaders into engine.pkg"
		VERBATIM
	)

	add_custom_target(engine_pkg ALL DEPENDS "${PENUMBRA_ENGINE_PKG}")
	add_dependencies(penumbra engine_pkg)
else()
	message(WARNING "shader_compiler is unavailable: engine.pkg will not be packaged")
endif()
