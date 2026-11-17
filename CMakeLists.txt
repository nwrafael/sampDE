cmake_minimum_required(VERSION 3.25)
project(sampde LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_subdirectory(third_party/raknet)
add_subdirectory(net)
if(WIN32)
	add_subdirectory(client)
endif()
add_subdirectory(tools/bot)

enable_testing()
add_subdirectory(tests)
