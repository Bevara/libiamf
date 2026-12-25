cmake_minimum_required(VERSION 3.7)
project(Filters)

include(filters.cmake)

add_definitions(-fpic)

SET(LIBIAMF_SRC
        ${CMAKE_CURRENT_SOURCE_DIR}/dec_iamf.c
        ${CMAKE_CURRENT_SOURCE_DIR}/ia_reader.c
        ${CMAKE_CURRENT_SOURCE_DIR}/iamf_stubs.c
)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/iamf_stubs.c PROPERTIES COMPILE_FLAGS "-fno-builtin")

# libiamf.a holds the decoder and its renderer (oar); the three others decode
# what an IAMF stream may contain.
SET(LIBIAMF_LIBS
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libiamf.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libopus.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libfdk-aac.a
        ${CMAKE_CURRENT_SOURCE_DIR}/lib/libFLAC.a
)

SET(LIBIAMF_INC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/include/iamf
)

# -Bsymbolic: other modules bring their own copy of Opus, FLAC or AAC.
add_filter(libiamf
        "${LIBIAMF_SRC}"
        "${LIBIAMF_LIBS}"
        []
        ""
        "${LIBIAMF_INC}"
        "-Wl,-Bsymbolic"
        "1")
