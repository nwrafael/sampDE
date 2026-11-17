add_library(sampde_net STATIC client.cpp)
target_include_directories(sampde_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sampde_net PUBLIC raknet)
