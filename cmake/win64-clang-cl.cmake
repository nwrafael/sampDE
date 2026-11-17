# Cross-compile to x86_64-pc-windows-msvc with clang-cl and an xwin splat (.dev/xwin).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

set(CMAKE_C_COMPILER clang-cl)
set(CMAKE_CXX_COMPILER clang-cl)
set(CMAKE_LINKER lld-link)
set(CMAKE_AR llvm-lib)
set(CMAKE_RC_COMPILER llvm-rc)
set(CMAKE_MT llvm-mt)

set(XWIN_DIR "${CMAKE_CURRENT_LIST_DIR}/../.dev/xwin" CACHE PATH "xwin splat directory")

set(_flags "--target=x86_64-pc-windows-msvc -fuse-ld=lld")
foreach(dir crt/include sdk/include/ucrt sdk/include/um sdk/include/shared)
	string(APPEND _flags " /imsvc \"${XWIN_DIR}/${dir}\"")
endforeach()
set(CMAKE_C_FLAGS_INIT "${_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_flags} /EHsc")

set(_libs "")
foreach(dir crt/lib/x86_64 sdk/lib/um/x86_64 sdk/lib/ucrt/x86_64)
	string(APPEND _libs " /libpath:\"${XWIN_DIR}/${dir}\"")
endforeach()
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_libs}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_libs}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_libs}")

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
