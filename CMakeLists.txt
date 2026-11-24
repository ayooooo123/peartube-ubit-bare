cmake_minimum_required(VERSION 3.25)

find_package(cmake-bare REQUIRED PATHS node_modules/cmake-bare)

project(peartube_ubit_bare C CXX)

option(BARE_ADDON "Build the uBit Bare native addon" ON)

bare_target(target)
message(STATUS "Found cmake-bare (target=${target})")

if(NOT BARE_ADDON)
  return()
endif()

if(NOT EXISTS "${CMAKE_BINARY_DIR}/_bare/package.json")
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_bare")
  file(WRITE "${CMAKE_BINARY_DIR}/_bare/package.json" "{}\n")
endif()

if(NOT DEFINED RUST_TARGET)
  if(target STREQUAL "darwin-arm64")
    set(RUST_TARGET "aarch64-apple-darwin")
  elseif(target STREQUAL "darwin-x64")
    set(RUST_TARGET "x86_64-apple-darwin")
  elseif(target STREQUAL "ios-arm64")
    set(RUST_TARGET "aarch64-apple-ios")
  elseif(target STREQUAL "ios-arm64-simulator")
    set(RUST_TARGET "aarch64-apple-ios-sim")
  elseif(target STREQUAL "linux-arm64")
    set(RUST_TARGET "aarch64-unknown-linux-gnu")
  elseif(target STREQUAL "linux-x64")
    set(RUST_TARGET "x86_64-unknown-linux-gnu")
  elseif(target STREQUAL "android-arm64")
    set(RUST_TARGET "aarch64-linux-android")
  else()
    message(FATAL_ERROR "Unsupported Bare target '${target}'; pass -DRUST_TARGET=<triple>")
  endif()
endif()

set(RUST_TARGET_DIR "${CMAKE_BINARY_DIR}/cargo" CACHE PATH "Cargo target directory")
set(RUST_STATIC_LIB "${RUST_TARGET_DIR}/${RUST_TARGET}/release/libpeartube_ubit_bare_ffi.a" CACHE FILEPATH "Rust staticlib")
option(SKIP_CARGO_BUILD "Use prebuilt RUST_STATIC_LIB instead of invoking cargo" OFF)

if(SKIP_CARGO_BUILD)
  if(NOT EXISTS "${RUST_STATIC_LIB}")
    message(FATAL_ERROR "SKIP_CARGO_BUILD=ON but RUST_STATIC_LIB not found: ${RUST_STATIC_LIB}")
  endif()
  add_custom_target(peartube_ubit_rust)
else()
  find_program(CARGO_EXECUTABLE cargo HINTS "$ENV{HOME}/.cargo/bin" REQUIRED)

  add_custom_command(
    OUTPUT "${RUST_STATIC_LIB}"
    COMMAND "${CMAKE_COMMAND}" -E env "CARGO_TARGET_DIR=${RUST_TARGET_DIR}"
            "${CARGO_EXECUTABLE}" build --release
            --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
            --target "${RUST_TARGET}"
    DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
      "${CMAKE_CURRENT_SOURCE_DIR}/src/lib.rs"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "Building Rust staticlib from pinned ubit SDK (${RUST_TARGET})"
    VERBATIM
  )

  add_custom_target(peartube_ubit_rust DEPENDS "${RUST_STATIC_LIB}")
endif()

add_bare_module(ubit)

target_sources(
  ${ubit}
  PRIVATE
    ubit/addon.c
)

target_include_directories(
  ${ubit}
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

add_dependencies(${ubit} peartube_ubit_rust)
add_dependencies(${ubit}_module peartube_ubit_rust)

target_link_libraries(
  ${ubit}_module
  PRIVATE
    "${RUST_STATIC_LIB}"
)

if(target MATCHES "^darwin" OR target MATCHES "^ios")
  target_link_libraries(${ubit}_module PRIVATE c++)
elseif(target MATCHES "^linux")
  target_link_libraries(${ubit}_module PRIVATE stdc++ pthread dl m)
  target_link_options(${ubit}_module PRIVATE -Wl,--strip-debug)
elseif(target MATCHES "^android")
  target_link_libraries(${ubit}_module PRIVATE c++_shared dl m log)
  target_link_options(
    ${ubit}_module
    PRIVATE
      -Wl,--unresolved-symbols=ignore-all
      -Wl,--undefined-version
      -Wl,--strip-debug
      -Wl,-z,max-page-size=16384
  )
endif()

set(PREBUILD_DIR "${CMAKE_CURRENT_SOURCE_DIR}/prebuilds/${target}")
add_custom_command(
  TARGET ${ubit}_module
  POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${PREBUILD_DIR}"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
          "$<TARGET_FILE:${ubit}_module>"
          "${PREBUILD_DIR}/peartube-ubit-bare.bare"
  COMMENT "Staging ${PREBUILD_DIR}/peartube-ubit-bare.bare"
  VERBATIM
)
