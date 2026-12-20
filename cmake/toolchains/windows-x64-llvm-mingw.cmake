# Cross-compile ke Windows x64 (UCRT) dari Linux memakai llvm-mingw.
# Dipakai oleh scripts/build-windows.sh (-DLLVM_MINGW_ROOT=...).

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

if(NOT LLVM_MINGW_ROOT AND DEFINED ENV{MH3_LLVM_MINGW})
  set(LLVM_MINGW_ROOT "$ENV{MH3_LLVM_MINGW}")
endif()

if(NOT LLVM_MINGW_ROOT)
  message(FATAL_ERROR "Set -DLLVM_MINGW_ROOT=<folder llvm-mingw> atau env MH3_LLVM_MINGW")
endif()

set(_triple x86_64-w64-mingw32)

set(CMAKE_C_COMPILER   "${LLVM_MINGW_ROOT}/bin/${_triple}-clang")
set(CMAKE_CXX_COMPILER "${LLVM_MINGW_ROOT}/bin/${_triple}-clang++")
set(CMAKE_ASM_COMPILER "${LLVM_MINGW_ROOT}/bin/${_triple}-clang")
set(CMAKE_RC_COMPILER  "${LLVM_MINGW_ROOT}/bin/llvm-windres")
set(CMAKE_AR           "${LLVM_MINGW_ROOT}/bin/llvm-ar"     CACHE FILEPATH "")
set(CMAKE_RANLIB       "${LLVM_MINGW_ROOT}/bin/llvm-ranlib" CACHE FILEPATH "")

set(CMAKE_FIND_ROOT_PATH "${LLVM_MINGW_ROOT}/${_triple}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# try_compile mengevaluasi ulang file ini, jadi variabelnya harus ikut.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES LLVM_MINGW_ROOT)
