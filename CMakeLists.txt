cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(NOT DEFINED ENV{KOS_BASE})
    message(FATAL_ERROR "Please define KOS_BASE to point to your SDK path!")
  endif()
endif()

project(APOLLO-DC)

find_package(CURL REQUIRED)

option(APOLLO_ENABLE_LOGGING "enables debug logging over UDP multicast" OFF)

if(APOLLO_ENABLE_LOGGING)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -DAPOLLO_ENABLE_LOGGING")
endif()

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11")
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -s")

include_directories(
  include
  tools/lan-discovery
  $ENV{KOS_PORTS}/include/freetype2
  $ENV{KOS_PORTS}/include/zlib
  $ENV{KOS_PORTS}/include/libzip
  $ENV{KOS_PORTS}/include/bzlib
)

link_directories(
  libs
)

# From vita shell CMakeLists - credits TheFlow
FUNCTION(ADD_RESOURCES out_var)
    SET(result)
    FOREACH(in_f ${ARGN})
        SET(out_f "${CMAKE_CURRENT_BINARY_DIR}/${in_f}.o")
        GET_FILENAME_COMPONENT(out_dir ${out_f} DIRECTORY)
        ADD_CUSTOM_COMMAND(OUTPUT ${out_f}
                COMMAND ${CMAKE_COMMAND} -E make_directory ${out_dir}
                COMMAND $ENV{KOS_BASE}/utils/bin2o/bin2o ${in_f} bsym${in_f} ${out_f}
                DEPENDS ${in_f}
                WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                COMMENT "Building resource ${out_f}"
                VERBATIM
                )
        LIST(APPEND result ${out_f})
    ENDFOREACH()
    SET(${out_var} "${result}" PARENT_SCOPE)
ENDFUNCTION()

file(GLOB res_files RELATIVE
  ${CMAKE_SOURCE_DIR}
  data/*.png
  data/*.s3m
)
add_resources(apollo_res ${res_files})

# The save and patch databases: apollo-patches for the Saves DB file name index
# below, and both for the disc image
set(APOLLO_SAVES_DIR "${CMAKE_SOURCE_DIR}/../apollo-saves" CACHE PATH "apollo-saves checkout (uses its DC/ folder)")
set(APOLLO_PATCHES_DIR "${CMAKE_SOURCE_DIR}/../apollo-patches" CACHE PATH "apollo-patches checkout")

# The Saves DB file name index (VMU file name -> Saves DB game): apollo-patches'
# dcsavedb.txt, built from apollo-saves' DC/ by its tools/gen_savedb.py (the
# same file the PS3, PS4 and Vita update packs ship). zlib-compressed and built
# in as binary_data_dcsavedb_z: 4-byte little-endian text size, then the zlib data
set(savedb_txt ${APOLLO_PATCHES_DIR}/dcsavedb.txt)
if(NOT EXISTS ${savedb_txt})
  message(FATAL_ERROR "Missing ${savedb_txt}: set APOLLO_PATCHES_DIR")
endif()
set(savedb_z ${CMAKE_CURRENT_BINARY_DIR}/data/dcsavedb.z)
add_custom_command(OUTPUT ${savedb_z}.o
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/data
  COMMAND python3 -c "import sys, zlib; d = open(sys.argv[1], 'rb').read(); open(sys.argv[2], 'wb').write(len(d).to_bytes(4, 'little') + zlib.compress(d, 9))" ${savedb_txt} data/dcsavedb.z
  COMMAND $ENV{KOS_BASE}/utils/bin2o/bin2o data/dcsavedb.z bsymdcsavedb ${savedb_z}.o
  DEPENDS ${savedb_txt}
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  COMMENT "Building resource ${savedb_z}.o"
  VERBATIM
)
list(APPEND apollo_res ${savedb_z}.o)

add_executable(${PROJECT_NAME}
  ${apollo_res}
  source/common.c
  source/dialog.c
  source/draw.c
  source/exec_cmd.c
  source/libfont.c
  source/main.c
  source/menu_hex.c
  source/menu_about.c
  source/menu_cheats.c
  source/menu_options.c
  source/menu_main.c
  source/saves.c
  source/settings.c
  source/sjis.c
  source/ttf_fonts.c
  source/util.c
  source/dcpad.c
  source/dcsave.c
  source/dcvmu.c
  source/vmu_dev.c
  source/vmu_card.c
  source/zip_util.c
  source/vmzip.c
  source/http.c
  source/lan_host.c
  tools/lan-discovery/lan_discovery.c
)

target_link_libraries(${PROJECT_NAME}
  mini18n
  CURL::libcurl
  SDL2
  pthread
  GL
  apollo
  mbedtls
  mbedx509
  mbedcrypto
  polarssl
  dbglogger
  freetype
  png
  bz2
  zip
  kosfat
  z
)

# Unscrambled binary, for loaders that run plain .bin files (DreamShell)
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} -R .stack -O binary $<TARGET_FILE:${PROJECT_NAME}> ${PROJECT_NAME}.BIN
  COMMENT "Building ${PROJECT_NAME}.BIN"
  VERBATIM
)

# Self-booting disc image: the app, plus app data and the offline Saves DB (see tools/make_disc.sh)
set(MKDCDISC "mkdcdisc" CACHE FILEPATH "mkdcdisc executable")

add_custom_target(cdi
  COMMAND ${CMAKE_COMMAND} -E env MKDCDISC=${MKDCDISC}
          sh ${CMAKE_SOURCE_DIR}/tools/make_disc.sh $<TARGET_FILE:${PROJECT_NAME}> ${APOLLO_SAVES_DIR} ${APOLLO_PATCHES_DIR} apollo-dc.cdi
  DEPENDS ${PROJECT_NAME}
  COMMENT "Building apollo-dc.cdi"
  VERBATIM
)
