cmake_minimum_required(VERSION 3.25)
project(sampde LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_subdirectory(third_party/raknet)

if(WIN32)
	set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
	set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
	set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
	add_subdirectory(third_party/zydis EXCLUDE_FROM_ALL)
	# SafetyHook looks Zydis up with find_package; the target already exists.
	file(WRITE ${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/zydis-config.cmake "")
	set(SAFETYHOOK_FETCH_ZYDIS OFF CACHE BOOL "" FORCE)
	add_subdirectory(third_party/safetyhook EXCLUDE_FROM_ALL)

	set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
	add_library(imgui STATIC ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
		${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp ${IMGUI_DIR}/backends/imgui_impl_dx12.cpp ${IMGUI_DIR}/backends/imgui_impl_win32.cpp)
	target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
	target_link_libraries(imgui PUBLIC d3dcompiler dxgi)
endif()
add_subdirectory(net)
if(WIN32)
	add_subdirectory(client)
	target_sources(sampde PRIVATE client/texmap.cpp)
endif()
add_subdirectory(tools/bot)

enable_testing()
add_subdirectory(tests)
add_executable(texmap_test tests/texmap_test.cpp client/texmap.cpp)
target_include_directories(texmap_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/client)
add_test(NAME texmap_test COMMAND texmap_test)
