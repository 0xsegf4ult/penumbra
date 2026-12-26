add_executable(editor)

target_include_directories(editor PRIVATE ${PROJECT_SOURCE_DIR}/external ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(editor PUBLIC penumbra::engine PRIVATE meshoptimizer)
target_sources(editor PRIVATE
	import/geometry.cpp
	import/qmap.cpp
	world/prefab.cpp
	world/state.cpp
	world/terrain.cpp
	widgets/console.cpp
	widgets/inspector.cpp
	widgets/scenegraph.cpp
	widgets/viewport.cpp
	core.cpp
	main.cpp)
set_target_properties(editor PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin")
