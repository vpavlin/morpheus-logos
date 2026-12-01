cmake_minimum_required(VERSION 3.14)
project(MorpheusBridgeCorePlugin LANGUAGES CXX)
if(DEFINED ENV{LOGOS_MODULE_BUILDER_ROOT})
    include($ENV{LOGOS_MODULE_BUILDER_ROOT}/cmake/LogosModule.cmake)
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/LogosModule.cmake")
    include(cmake/LogosModule.cmake)
else()
    message(FATAL_ERROR "LogosModule.cmake not found")
endif()
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/metadata.json" METADATA_JSON)
string(JSON MODULE_NAME GET ${METADATA_JSON} name)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Network)
logos_module(
    NAME ${MODULE_NAME}
    SOURCES
        src/morpheus_bridge_core_impl.h
        src/morpheus_bridge_core_impl.cpp
        src/mlb_crypto.hpp
        src/mlb_tunnel.hpp
        src/mlb_bridge.hpp
        src/loam/delivery_transport.hpp
        src/loam/segment_compat.hpp
    INCLUDE_DIRS src
    FIND_PACKAGES OpenSSL
    LINK_LIBRARIES OpenSSL::Crypto Qt6::Network ZLIB::ZLIB
)
