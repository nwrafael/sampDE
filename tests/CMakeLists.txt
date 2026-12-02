add_executable(net_test net_test.cpp)
target_link_libraries(net_test PRIVATE sampde_net)
add_test(NAME net_test COMMAND net_test)

add_executable(config_test config_test.cpp ../client/config.cpp)
target_include_directories(config_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME config_test COMMAND config_test)

add_executable(world_rules_test world_rules_test.cpp)
target_include_directories(world_rules_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME world_rules_test COMMAND world_rules_test)

add_executable(render_mode_test render_mode_test.cpp)
target_include_directories(render_mode_test PRIVATE ${CMAKE_SOURCE_DIR}/client)
add_test(NAME render_mode_test COMMAND render_mode_test)
