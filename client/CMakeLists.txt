add_library(sampde SHARED main.cpp game.cpp session.cpp)
target_link_libraries(sampde PRIVATE safetyhook sampde_net shell32)
