# Builds Yabgu's engine into the app as libyabgu.so. The engine is the same
# yabgu_core.c the desktop version uses, at the root of the repo, so the
# phone and the computer always make the same encrypted files.
cmake_minimum_required(VERSION 3.22.1)
project(yabgu C)

set(YABGU_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
if(NOT EXISTS ${YABGU_ROOT}/yabgu_core.c)
    message(FATAL_ERROR "Can't find yabgu_core.c. The android folder must sit inside the Yabgu repo.")
endif()

add_library(yabgu SHARED
    yabgu_jni.c
    ${YABGU_ROOT}/yabgu_core.c
    ${YABGU_ROOT}/argon2/argon2.c
    ${YABGU_ROOT}/argon2/core.c
    ${YABGU_ROOT}/argon2/ref.c
    ${YABGU_ROOT}/argon2/thread.c
    ${YABGU_ROOT}/argon2/encoding.c
    ${YABGU_ROOT}/argon2/blake2/blake2b.c)

target_include_directories(yabgu PRIVATE ${YABGU_ROOT} ${YABGU_ROOT}/argon2)
target_compile_definitions(yabgu PRIVATE ARGON2_NO_THREADS)
target_compile_options(yabgu PRIVATE -O2 -Wall -fvisibility=hidden)   # only the JNI functions are exported
