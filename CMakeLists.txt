cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic -fvisibility=hidden)

SET(LIBIAMF_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_iamf.c
        ${CMAKE_CURRENT_SOURCE_DIR}/ia_reader.c
        ${CMAKE_CURRENT_SOURCE_DIR}/ia_split.c
        ${CMAKE_CURRENT_SOURCE_DIR}/iamf_stubs.c
)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/iamf_stubs.c PROPERTIES COMPILE_FLAGS "-fno-builtin")

# libiamf.a holds the reader of the stream and its renderer (oar). Opus, AAC and
# FLAC are decoded by other filters.
SET(LIBIAMF_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libiamf.a
)

SET(LIBIAMF_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/iamf
)

add_filter(libiamf
        "${LIBIAMF_SRC}"
        "${LIBIAMF_LIBS}"
        []
        ""
        "${LIBIAMF_INC}"
        ""
        "1")
