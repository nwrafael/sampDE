add_executable(net_test net_test.cpp)
target_link_libraries(net_test PRIVATE sampde_net)
add_test(NAME net_test COMMAND net_test)
