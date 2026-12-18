# iOS Store native engine (C++20): App Store protocol, Apple SAP/ADI guests in
# Unicorn, asset extraction and FairPlay decryption.
#
# Android: built by Gradle (externalNativeBuild) into libipaengine.so.
# Host (macOS/Linux) development build with tests and a probe CLI:
#   cmake -S app/src/main/cpp -B build/host -G Ninja -DIPA_HOST=ON \
#         -DCMAKE_CXX_COMPILER=/usr/bin/clang++ -DCMAKE_BUILD_TYPE=Debug
#   cmake --build build/host && build/host/ipa_test_core
# IPA_MODULES limits which module directories are compiled (core is always built).
cmake_minimum_required(VERSION 3.22)
project(ipaengine C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(IPA_HOST "Build host library, tests and probe instead of the Android library" OFF)
option(IPA_SANITIZE "Host: build with AddressSanitizer + UBSan" ON)
set(IPA_MODULES "core;assets;sap;adi;store;fairplay;engine" CACHE STRING "Module directories to build")
list(APPEND IPA_MODULES core)
list(REMOVE_DUPLICATES IPA_MODULES)

get_filename_component(IPA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(UNICORN_VERSION 2.1.4)
set(UNICORN_INCLUDE_DIR "${IPA_REPO_ROOT}/build/unicorn-src/unicorn-${UNICORN_VERSION}/include"
    CACHE PATH "Unicorn public headers")

# Module -> source directories.
set(IPA_DIRS_core core emu)
set(IPA_DIRS_assets assets)
set(IPA_DIRS_sap sap)
set(IPA_DIRS_adi adi)
set(IPA_DIRS_store store)
set(IPA_DIRS_fairplay fairplay)
set(IPA_DIRS_engine engine)

# Host-only escape hatch while modules are developed in parallel: a regex of
# source paths to leave out (e.g. -DIPA_EXCLUDE="core/zip\\.cpp|core/plist\\.cpp").
set(IPA_EXCLUDE "" CACHE STRING "Regex of sources to exclude (host development only)")

function(ipa_module_sources module out)
    set(result)
    foreach(dir IN LISTS IPA_DIRS_${module})
        file(GLOB_RECURSE found CONFIGURE_DEPENDS
             "${CMAKE_CURRENT_SOURCE_DIR}/${dir}/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/${dir}/*.c")
        list(APPEND result ${found})
    endforeach()
    if(IPA_HOST AND IPA_EXCLUDE)
        list(FILTER result EXCLUDE REGEX "${IPA_EXCLUDE}")
    endif()
    set(${out} ${result} PARENT_SCOPE)
endfunction()

set(IPA_COMMON_FLAGS -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

find_package(ZLIB REQUIRED)

if(NOT IPA_HOST)
    # ---------------- Android shared library ----------------
    set(UNICORN_LIBRARY
        "${IPA_REPO_ROOT}/build/unicorn-android-${UNICORN_VERSION}-${ANDROID_ABI}/libunicorn.so"
        CACHE FILEPATH "Unicorn Android shared library")
    add_library(unicorn SHARED IMPORTED)
    set_target_properties(unicorn PROPERTIES IMPORTED_LOCATION "${UNICORN_LIBRARY}"
                          IMPORTED_NO_SONAME OFF)

    set(sources)
    foreach(module IN LISTS IPA_MODULES)
        ipa_module_sources(${module} module_sources)
        list(APPEND sources ${module_sources})
    endforeach()
    file(GLOB platform_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/*.cpp")
    add_library(ipaengine SHARED ${sources} ${platform_sources})
    target_include_directories(ipaengine PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${UNICORN_INCLUDE_DIR}")
    target_compile_options(ipaengine PRIVATE ${IPA_COMMON_FLAGS} -fvisibility=hidden -fno-rtti
                           -ffunction-sections -fdata-sections -flto=thin
                           # Cold protocol/glue code uses -Os for binary size; CPU-bound crypto,
                           # compression and FairPlay kernels below override with -O2.
                           -Os)
    set(IPA_HOT_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/core/crypto.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/core/crypto_aes.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/core/crypto_p256.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/core/crypto_rsa.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/core/compress.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/lzfse.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/lzbitmap.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/sap_aea.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/fairplay/fairplay_supf.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/fairplay/fairplay_codesign.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/fairplay/fairplay_page.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/fairplay/fairplay_decrypt.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/fairplay/current/outer.cpp")
    set_source_files_properties(${IPA_HOT_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")
    target_link_options(ipaengine PRIVATE -flto=thin -Wl,--gc-sections -Wl,--icf=safe -Wl,-z,max-page-size=16384
                        -Wl,--exclude-libs,ALL -Wl,-z,relro -Wl,-z,now)
    target_link_libraries(ipaengine PRIVATE unicorn ZLIB::ZLIB log android)

    # Optional on-device benchmark CLI (offline methods only): -DIPA_ANDROID_PROBE=ON
    option(IPA_ANDROID_PROBE "Also build an offline ipaengine-probe executable for adb" OFF)
    if(IPA_ANDROID_PROBE)
        list(FILTER sources EXCLUDE REGEX ".*/platform/android/.*")
        add_executable(ipaengine-probe ${sources} "${CMAKE_CURRENT_SOURCE_DIR}/platform/host/probe_main.cpp")
        target_include_directories(ipaengine-probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${UNICORN_INCLUDE_DIR}")
        target_compile_options(ipaengine-probe PRIVATE ${IPA_COMMON_FLAGS} -fno-rtti -O2)
        target_link_options(ipaengine-probe PRIVATE -Wl,-z,max-page-size=16384)
        target_link_libraries(ipaengine-probe PRIVATE unicorn ZLIB::ZLIB log)
    endif()
    return()
endif()

# ---------------- Host development build ----------------
set(UNICORN_LIBRARY "${IPA_REPO_ROOT}/build/unicorn-host/build/libunicorn${CMAKE_SHARED_LIBRARY_SUFFIX}"
    CACHE FILEPATH "Unicorn host shared library")
find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

if(IPA_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(unicorn SHARED IMPORTED)
set_target_properties(unicorn PROPERTIES IMPORTED_LOCATION "${UNICORN_LIBRARY}")

set(IPA_HOST_LIBS)
foreach(module IN LISTS IPA_MODULES)
    ipa_module_sources(${module} module_sources)
    if(module_sources)
        add_library(ipa_${module} STATIC ${module_sources})
        target_include_directories(ipa_${module} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${UNICORN_INCLUDE_DIR}")
        target_compile_options(ipa_${module} PRIVATE ${IPA_COMMON_FLAGS})
        list(APPEND IPA_HOST_LIBS ipa_${module})
    endif()
endforeach()

file(GLOB host_platform_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/host/*.cpp")
list(FILTER host_platform_sources EXCLUDE REGEX ".*/probe_main\\.cpp$")
add_library(ipa_host_platform STATIC ${host_platform_sources})
target_include_directories(ipa_host_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" ${CURL_INCLUDE_DIRS})
target_link_libraries(ipa_host_platform PUBLIC CURL::libcurl)

set(IPA_ALL_LINK ${IPA_HOST_LIBS} ipa_host_platform unicorn ZLIB::ZLIB Threads::Threads)
if(APPLE)
    # Apple's linker resolves symbols across all static archives on the command line.
else()
    set(IPA_ALL_LINK -Wl,--start-group ${IPA_HOST_LIBS} -Wl,--end-group ipa_host_platform unicorn ZLIB::ZLIB Threads::Threads)
endif()

# Probe CLI (platform/host/probe_main.cpp), only when every module is built.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/host/probe_main.cpp" AND "engine" IN_LIST IPA_MODULES)
    add_executable(ipaengine-probe "${CMAKE_CURRENT_SOURCE_DIR}/platform/host/probe_main.cpp")
    target_link_libraries(ipaengine-probe PRIVATE ${IPA_ALL_LINK})
    set_target_properties(ipaengine-probe PROPERTIES BUILD_RPATH "${IPA_REPO_ROOT}/build/unicorn-host/build")
endif()

# Tests: tests/<module>/*.cpp -> ipa_test_<module>.
foreach(module IN LISTS IPA_MODULES)
    file(GLOB test_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${module}/*.cpp")
    if(IPA_EXCLUDE)
        list(FILTER test_sources EXCLUDE REGEX "${IPA_EXCLUDE}")
    endif()
    if(test_sources)
        add_executable(ipa_test_${module} ${test_sources} "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_main.cpp")
        target_include_directories(ipa_test_${module} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_compile_definitions(ipa_test_${module} PRIVATE
            IPA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
            IPA_REPO_ROOT="${IPA_REPO_ROOT}")
        target_link_libraries(ipa_test_${module} PRIVATE ${IPA_ALL_LINK})
        set_target_properties(ipa_test_${module} PROPERTIES BUILD_RPATH "${IPA_REPO_ROOT}/build/unicorn-host/build")
    endif()
endforeach()
