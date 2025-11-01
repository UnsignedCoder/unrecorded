cmake_minimum_required(VERSION 4.0)
project(native)

set(CMAKE_CXX_STANDARD 23)

add_library(native SHARED
        backend/Source/Private/logger.cpp
        backend/Source/Public/logger.h
)
