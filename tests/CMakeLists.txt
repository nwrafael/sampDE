add_executable(net_test net_test.cpp)
target_link_libraries(net_test PRIVATE sampde_net)
add_test(NAME net_test COMMAND net_test)

add_executable(config_test config_test.cpp ../client/config.cpp)
target_include_directories(config_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME config_test COMMAND config_test)

add_executable(render_mode_test render_mode_test.cpp)
target_include_directories(render_mode_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME render_mode_test COMMAND render_mode_test)

add_executable(key_mapping_test key_mapping_test.cpp)
target_include_directories(key_mapping_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME key_mapping_test COMMAND key_mapping_test)

add_executable(objects_cpu_test objects_cpu_test.cpp)
target_include_directories(objects_cpu_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
target_link_libraries(objects_cpu_test PRIVATE sampde_net)
add_test(NAME objects_cpu_test COMMAND objects_cpu_test)

add_executable(vehicle_palette_test vehicle_palette_test.cpp)
target_include_directories(vehicle_palette_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME vehicle_palette_test COMMAND vehicle_palette_test)

add_executable(minimap_overlay_test minimap_overlay_test.cpp)
target_include_directories(minimap_overlay_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME minimap_overlay_test COMMAND minimap_overlay_test)

add_executable(chat_scroll_test chat_scroll_test.cpp)
target_include_directories(chat_scroll_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME chat_scroll_test COMMAND chat_scroll_test)

add_executable(map_cache_test map_cache_test.cpp ../client/config.cpp)
target_include_directories(map_cache_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
target_link_libraries(map_cache_test PRIVATE sampde_net)
add_test(NAME map_cache_test COMMAND map_cache_test)

add_executable(slotmap_test slotmap_test.cpp ../client/slotmap.cpp)
target_include_directories(slotmap_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME slotmap_test COMMAND slotmap_test)

add_executable(encoding_models_test encoding_models_test.cpp)
target_include_directories(encoding_models_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME encoding_models_test COMMAND encoding_models_test)

add_executable(world_map_test world_map_test.cpp)
target_include_directories(world_map_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME world_map_test COMMAND world_map_test)
