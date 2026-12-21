cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(fish_box)

# ---- P1 素材包：assets_src/*.png -> build/assets.bin -> 随 idf.py flash 烧到 0x310000 ----
idf_build_get_property(python PYTHON)
set(ASSET_SRC_DIR "${CMAKE_SOURCE_DIR}/assets_src")
set(ASSET_OUT "${CMAKE_BINARY_DIR}/assets.bin")
file(GLOB ASSET_IMAGES CONFIGURE_DEPENDS
     "${ASSET_SRC_DIR}/*.png" "${ASSET_SRC_DIR}/*.jpg" "${ASSET_SRC_DIR}/*.jpeg")

add_custom_command(
    OUTPUT "${ASSET_OUT}"
    COMMAND "${python}" "${CMAKE_SOURCE_DIR}/tools/asset_pack.py"
            --src "${ASSET_SRC_DIR}" --out "${ASSET_OUT}" --max-bytes 4194304
    DEPENDS ${ASSET_IMAGES} "${CMAKE_SOURCE_DIR}/tools/asset_pack.py"
    COMMENT "Packing assets -> assets.bin"
    VERBATIM)
add_custom_target(assets_pack ALL DEPENDS "${ASSET_OUT}")

if(TARGET flash)
    esptool_py_flash_target_image(flash assets 0x310000 "${ASSET_OUT}")
    add_dependencies(flash assets_pack)
else()
    message(WARNING "flash target not found; assets image not registered for flashing")
endif()
