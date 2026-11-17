add_library(sampde SHARED main.cpp chat.cpp game.cpp render.cpp session.cpp)
target_link_libraries(sampde PRIVATE imgui safetyhook sampde_net shell32)
