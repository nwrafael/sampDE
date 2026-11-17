file(GLOB RAKNET_SOURCES CONFIGURE_DEPENDS Source/*.cpp)
list(REMOVE_ITEM RAKNET_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/Source/_findfirst.cpp)

add_library(raknet STATIC ${RAKNET_SOURCES} SAMPRakNet.cpp)

target_compile_definitions(raknet PUBLIC RAKNET_LEGACY PACKETS_PER_TICK=3)
target_include_directories(raknet PUBLIC Include ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE Include/raknet)

if(WIN32)
	target_compile_definitions(raknet PRIVATE _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS WIN32_LEAN_AND_MEAN)
	target_compile_definitions(raknet PUBLIC NOMINMAX)
	target_link_libraries(raknet PUBLIC ws2_32)
else()
	target_link_libraries(raknet PUBLIC pthread)
endif()

# Legacy third-party code: keep the build quiet.
target_compile_options(raknet PRIVATE -w)
