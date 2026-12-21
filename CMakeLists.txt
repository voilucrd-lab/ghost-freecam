cmake_minimum_required(VERSION 3.22)

project(ghost_freecam LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(MOD_ID "ghost_freecam" CACHE STRING "Ten thu muc mod (khong dau, khong cach)")
set(MOD_NAME "Ghost Freecam" CACHE STRING "Ten hien thi")
set(MOD_AUTHOR "ghost-freecam" CACHE STRING "Tac gia")
set(MOD_VERSION "1.0.0" CACHE STRING "Phien ban")
set(LIP_ID "github.com/voilucrd-lab/ghost-freecam" CACHE STRING "Id goi lip (github.com/<user>/<repo>)")

if(NOT ANDROID)
    message(FATAL_ERROR "Chi build duoc bang Android NDK toolchain (xem .github/workflows/build.yml)")
endif()

if(NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "Chi ho tro arm64-v8a, dang la: ${CMAKE_ANDROID_ARCH_ABI}")
endif()

# ---- Preloader SDK (giong template chinh thuc cua LeviLauncher) -------------
include(FetchContent)

FetchContent_Declare(
    preloader_android
    GIT_REPOSITORY https://github.com/LiteLDev/preloader-android.git
    # QUAN TRONG: header SDK phai khop voi libpreloader.so cua LeviLauncher dang cai.
    # Tag 0.2.2 / 0.2.3 THIEU ModuleInfo::onKeybind (+ ButtonInfo::activeIconData) nen
    # struct bi lech layout -> registerModule() crash SIGBUS. Ghim vao commit moi nhat (main).
    GIT_TAG cc08b40a31471d3e2dedb267f5f17b28da2b0604
    SOURCE_SUBDIR cmake/preloader-sdk
)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
)
FetchContent_Declare(
    boost_pfr
    GIT_REPOSITORY https://github.com/boostorg/pfr.git
    GIT_TAG boost-1.88.0
)
FetchContent_Declare(
    magic_enum
    GIT_REPOSITORY https://github.com/Neargye/magic_enum.git
    GIT_TAG v0.9.7
)
FetchContent_Declare(
    fmt
    GIT_REPOSITORY https://github.com/fmtlib/fmt.git
    GIT_TAG 11.2.0
)
set(FMT_DOC OFF CACHE BOOL "Disable fmt docs" FORCE)
set(FMT_TEST OFF CACHE BOOL "Disable fmt tests" FORCE)
set(FMT_INSTALL OFF CACHE BOOL "Disable fmt install rules" FORCE)
FetchContent_MakeAvailable(preloader_android nlohmann_json boost_pfr magic_enum fmt)

FetchContent_GetProperties(preloader_android)
set(LEVI_PRELOADER_INCLUDE_DIR "${preloader_android_SOURCE_DIR}/include")

option(LEVI_LINK_PRELOADER
       "Build va link target preloader (mac dinh BAT - nhu template chinh thuc)" ON)

if(LEVI_LINK_PRELOADER AND NOT TARGET preloader)
    add_subdirectory("${preloader_android_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_preloader_android")
endif()

# ---- Thu vien mod ------------------------------------------------------------
add_library(${MOD_ID} SHARED main.cpp)

set_target_properties(${MOD_ID} PROPERTIES OUTPUT_NAME "${MOD_ID}")

target_include_directories(${MOD_ID} PRIVATE "${LEVI_PRELOADER_INCLUDE_DIR}")

target_compile_options(${MOD_ID} PRIVATE
    $<$<COMPILE_LANG_AND_ID:CXX,Clang,GNU>:-fvisibility=hidden -fvisibility-inlines-hidden>)

# Android 15+: can le trang nho 16 KB
target_link_options(${MOD_ID} PRIVATE "-Wl,-z,max-page-size=16384")

find_library(log-lib log REQUIRED)
target_link_libraries(${MOD_ID} PRIVATE ${log-lib} fmt::fmt)

if(TARGET preloader)
    target_link_libraries(${MOD_ID} PRIVATE preloader)
else()
    target_link_options(${MOD_ID} PRIVATE "-Wl,--unresolved-symbols=ignore-all")
endif()

if(NOT CMAKE_STRIP)
    message(FATAL_ERROR "Can CMAKE_STRIP de strip thu vien")
endif()
add_custom_command(TARGET ${MOD_ID} POST_BUILD
    COMMAND "${CMAKE_STRIP}" --strip-unneeded "$<TARGET_FILE:${MOD_ID}>"
    COMMENT "Strip $<TARGET_FILE_NAME:${MOD_ID}>"
    VERBATIM)

# ---- manifest.json + lip.toml --------------------------------------------------
string(CONFIGURE [=[
{
  "type": "preload-native",
  "name": "@MOD_NAME@",
  "author": "@MOD_AUTHOR@",
  "version": "@MOD_VERSION@",
  "entry": "lib@MOD_ID@.so",
  "icon": "",
  "minecraft_versions": []
}
]=] MANIFEST_TEXT @ONLY)
file(WRITE "${CMAKE_BINARY_DIR}/manifest.json" "${MANIFEST_TEXT}")

string(CONFIGURE [=[
format = 4
id = "@LIP_ID@"
version = "@MOD_VERSION@"

[info]
name = "@MOD_NAME@"
description = "Nut ma tren man hinh: bam de bay luon (spectator), bam lai de ve binh thuong."
tags = ["utility", "client"]

[[variants.""]]
side = "client"
platform = "android-arm64"

[[variants."".assets]]
type = "self"
place = [{ src = "@MOD_ID@/", dest = "mods/@MOD_ID@/" }]
]=] LIP_TEXT @ONLY)
file(WRITE "${CMAKE_BINARY_DIR}/lip.toml" "${LIP_TEXT}")

# ---- Dong goi ---------------------------------------------------------------------
#  1) <id>-<ver>-arm64-v8a.levipack      : import bang "Nhap mod" cua LeviLauncher
#  2) <id>-<ver>-arm64-v8a-package.zip   : co lip.toml o goc, cai bang muc "Cai goi"
set(PKG_ROOT "${CMAKE_BINARY_DIR}/package")
set(LIP_ROOT "${CMAKE_BINARY_DIR}/package-lip")
set(OUT_LEVIPACK "${CMAKE_BINARY_DIR}/${MOD_ID}-${MOD_VERSION}-arm64-v8a.levipack")
set(OUT_LIPZIP "${CMAKE_BINARY_DIR}/${MOD_ID}-${MOD_VERSION}-arm64-v8a-package.zip")

add_custom_target(levi_package
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${PKG_ROOT}" "${LIP_ROOT}" "${OUT_LEVIPACK}" "${OUT_LIPZIP}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${PKG_ROOT}/${MOD_ID}" "${LIP_ROOT}/${MOD_ID}"
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${MOD_ID}>" "${PKG_ROOT}/${MOD_ID}/lib${MOD_ID}.so"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_BINARY_DIR}/manifest.json" "${PKG_ROOT}/${MOD_ID}/manifest.json"
    COMMAND "${CMAKE_COMMAND}" -E chdir "${PKG_ROOT}" "${CMAKE_COMMAND}" -E tar cf "${OUT_LEVIPACK}" --format=zip "${MOD_ID}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${PKG_ROOT}/${MOD_ID}" "${LIP_ROOT}/${MOD_ID}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_BINARY_DIR}/lip.toml" "${LIP_ROOT}/lip.toml"
    COMMAND "${CMAKE_COMMAND}" -E chdir "${LIP_ROOT}" "${CMAKE_COMMAND}" -E tar cf "${OUT_LIPZIP}" --format=zip lip.toml "${MOD_ID}"
    DEPENDS ${MOD_ID}
    COMMENT "Dong goi ${MOD_ID} cho LeviLauncher"
    VERBATIM)
