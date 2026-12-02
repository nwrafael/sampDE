add_library(sampde SHARED audiostream.cpp config.cpp custom_models.cpp main.cpp chat.cpp commands.cpp deathwindow.cpp dialog.cpp game.cpp gametext.cpp input.cpp labels.cpp loadscreen.cpp loadwindow.cpp materials.cpp menu.cpp objectselect.cpp preview.cpp render.cpp scoreboard.cpp session.cpp spawnscreen.cpp textdraw.cpp vehicles.cpp world.cpp)
target_link_libraries(sampde PRIVATE imgui safetyhook sampde_net advapi32 shell32 gdi32 ole32 oleaut32 windowscodecs mfplat mfuuid winhttp)
set_source_files_properties(loadscreen.cpp PROPERTIES COMPILE_OPTIONS -Wno-c23-extensions) # #embed
