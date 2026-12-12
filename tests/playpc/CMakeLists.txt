cmake_minimum_required(VERSION 3.20)
project(UnityRecomp-PlayPC LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Select a Windows x64 toolchain for the Play PC SDK")
endif()

set(PLAY_PC_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../SDKs/GooglePlayPC/cpp"
    CACHE PATH "Path to the extracted Google Play Games PC C++ SDK")
set(PLAY_PC_IMPORTS "${PLAY_PC_SDK}/imports/x64")

add_executable(UnityRecomp-PlayPC main.cpp)
target_compile_features(UnityRecomp-PlayPC PRIVATE cxx_std_17)
target_include_directories(UnityRecomp-PlayPC PRIVATE "${PLAY_PC_SDK}/includes")
target_link_libraries(UnityRecomp-PlayPC PRIVATE "${PLAY_PC_IMPORTS}/play_pc_sdk.lib")
add_custom_command(TARGET UnityRecomp-PlayPC POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PLAY_PC_IMPORTS}/play_pc_sdk.dll"
        "$<TARGET_FILE_DIR:UnityRecomp-PlayPC>" VERBATIM)
