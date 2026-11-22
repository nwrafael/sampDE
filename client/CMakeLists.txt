add_library(sampde SHARED main.cpp chat.cpp deathwindow.cpp dialog.cpp game.cpp gametext.cpp input.cpp labels.cpp materials.cpp render.cpp scoreboard.cpp session.cpp spawnscreen.cpp vehicles.cpp world.cpp)
target_link_libraries(sampde PRIVATE imgui safetyhook sampde_net shell32 gdi32)
