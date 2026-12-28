add_library(engine_asset_baker STATIC)
add_library(penumbra::asset_baker ALIAS engine_asset_baker)

target_compile_features(engine_asset_baker PUBLIC cxx_std_23)
target_include_directories(engine_asset_baker
	PUBLIC ${CMAKE_CURRENT_LIST_DIR}/include
	PRIVATE ${PROJECT_SOURCE_DIR}/external
)
target_link_libraries(engine_asset_baker
	PUBLIC penumbra::engine
	PRIVATE meshoptimizer ispc_texture_compressor
)
target_sources(engine_asset_baker PRIVATE
	asset_store.cpp
	collision.cpp
	geometry.cpp
	manifest.cpp
	material.cpp
	texture.cpp
)
