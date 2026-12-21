cmake_minimum_required(VERSION 3.14)
project(RlnGifterUiPlugin LANGUAGES CXX)

if(DEFINED ENV{LOGOS_MODULE_BUILDER_ROOT})
    include($ENV{LOGOS_MODULE_BUILDER_ROOT}/cmake/LogosModule.cmake)
else()
    message(FATAL_ERROR "LogosModule.cmake not found. Set LOGOS_MODULE_BUILDER_ROOT.")
endif()

# rln_gifter, or rln_gifter_backend when the builder builds the backend as a core module.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/metadata.json" METADATA_JSON)
string(JSON MODULE_NAME GET ${METADATA_JSON} name)

logos_module(
    NAME ${MODULE_NAME}
    REP_FILE src/GifterBackend.rep
    SOURCES
        src/GifterBackend.h
        src/GifterBackend.cpp
    INCLUDE_DIRS
        src
)
