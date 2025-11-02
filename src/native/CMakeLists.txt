cmake_minimum_required(VERSION 3.5)
project(native)

set(CMAKE_CXX_STANDARD 23)

include_directories(${CMAKE_SOURCE_DIR}/Dependencies)
include_directories(${PROJECT_SOURCE_DIR}/backend/Source/Include)

add_library(native SHARED
        backend/dllmain.cpp
        backend/Source/Internal/Logger.cpp
        backend/Source/Include/SearchApi.h
)

