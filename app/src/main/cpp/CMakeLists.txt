cmake_minimum_required(VERSION 3.22.1)
project(ps2launcher LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(native_app_glue STATIC
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c
)
target_include_directories(native_app_glue PUBLIC
    ${ANDROID_NDK}/sources/android/native_app_glue
)

add_library(ps2launcher SHARED main.cpp)
target_link_libraries(ps2launcher
    native_app_glue
    android
    log
    EGL
    GLESv3
    aaudio
    dl
)
# Wajib agar LLD tidak menghapus ANativeActivity_onCreate
target_link_options(ps2launcher PRIVATE "-u" "ANativeActivity_onCreate")
