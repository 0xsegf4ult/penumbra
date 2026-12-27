add_executable(world_import)

target_include_directories(world_import PRIVATE ${PROJECT_SOURCE_DIR}/external)
target_link_libraries(world_import PRIVATE penumbra::asset_baker fastgltf)
target_sources(world_import PRIVATE
	main.cpp
)
set_target_properties(world_import PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
