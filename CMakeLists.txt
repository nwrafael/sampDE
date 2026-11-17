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
endif()
add_subdirectory(net)
if(WIN32)
	add_subdirectory(client)
endif()
add_subdirectory(tools/bot)

enable_testing()
add_subdirectory(tests)
