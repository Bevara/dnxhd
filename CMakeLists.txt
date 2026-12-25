cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(DNXHD_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_dnxhd.c
        ${CMAKE_CURRENT_SOURCE_DIR}/vc3.c
)

# No third-party archive: the decoder is in vc3.c.
SET(DNXHD_LIBS)

SET(DNXHD_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_filter(dnxhd
        "${DNXHD_SRC}"
        "${DNXHD_LIBS}"
        []
        ""
        "${DNXHD_INC}"
        ""
        "1")
