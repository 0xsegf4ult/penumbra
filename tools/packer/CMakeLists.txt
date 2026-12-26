cmake_minimum_required(VERSION 3.30.5)

add_executable(vfs_packer
    main.cpp
)

set_target_properties(vfs_packer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
