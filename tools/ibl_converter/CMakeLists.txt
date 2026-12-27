cmake_minimum_required(VERSION 3.30.5)

add_executable(ibl_converter
    main.cpp
)

target_include_directories(ibl_converter PRIVATE ${PROJECT_SOURCE_DIR}/external ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(ibl_converter PRIVATE penumbra::engine penumbra::asset_baker ispc_texture_compressor)
set_target_properties(ibl_converter PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
