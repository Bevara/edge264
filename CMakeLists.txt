cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(edge264_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/dec_edge264.c
    ${CMAKE_CURRENT_SOURCE_DIR}/edge264_stubs.c
)

SET(edge264_INCLUDE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

SET(edge264_LIB
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/libedge264.a
)

add_filter(edge264
        "${edge264_SRC}"
        "${edge264_LIB}"
        []
        ""
        "${edge264_INCLUDE}"
        ""
        "1")
