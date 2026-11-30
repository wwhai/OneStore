cmake_minimum_required(VERSION 3.16)

if(ESP_PLATFORM)
    if(CMAKE_BUILD_EARLY_EXPANSION)
        idf_component_register(INCLUDE_DIRS core/include runtime/include pal/pal_esp32 sim ui
            REQUIRES esp_http_client fatfs wear_levelling esp_timer mbedtls esp_adc)
        return()
    endif()
    include("${CMAKE_CURRENT_LIST_DIR}/cmake/Dependencies.cmake")
    FetchContent_MakeAvailable(onestore_monocypher onestore_lua onestore_lvgl)
    set(ONESTORE_LUA_SOURCES
        lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject
        lopcodes lparser lstate lstring ltable ltm lundump lvm lzio
        lauxlib lbaselib lmathlib lstrlib ltablib)
    list(TRANSFORM ONESTORE_LUA_SOURCES PREPEND "${onestore_lua_SOURCE_DIR}/src/")
    list(TRANSFORM ONESTORE_LUA_SOURCES APPEND ".c")
    file(GLOB_RECURSE ONESTORE_LVGL_SOURCES "${onestore_lvgl_SOURCE_DIR}/src/*.c")
    idf_component_register(
        SRCS core/os_core.c core/os_json.c core/os_manifest.c core/os_package.c
             core/native/onenb_verify.c core/native/onenb_reloc.c core/native/onenb_image.c
             core/native/one_api.c core/native/onenb_loader.c
             core/os_sha256.c core/os_crc32.c core/os_version.c pal/pal_esp32/pal_esp32.c
             pal/common/os_ed25519.c pal/common/os_native_log.c
             runtime/os_lua_rt.c runtime/os_api_lua.c sim/store_ui.c ui/store_cli.c
             ${ONESTORE_LUA_SOURCES}
             config/onestore_font_16.c ${ONESTORE_LVGL_SOURCES}
             "${onestore_monocypher_SOURCE_DIR}/src/monocypher.c"
             "${onestore_monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c"
        INCLUDE_DIRS core/include runtime/include pal/pal_esp32 sim ui
             "${onestore_lua_SOURCE_DIR}/src" "${onestore_lvgl_SOURCE_DIR}" config
        PRIV_INCLUDE_DIRS core core/native runtime pal/common "${onestore_monocypher_SOURCE_DIR}/src"
             "${onestore_monocypher_SOURCE_DIR}/src/optional"
        REQUIRES esp_http_client fatfs wear_levelling esp_timer mbedtls esp_adc)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC LUA_32BITS=1 LV_CONF_INCLUDE_SIMPLE=1)
    return()
endif()

project(OneStore VERSION 1.0.0 LANGUAGES C)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

include(CTest)
add_library(onestore_contract INTERFACE)
target_include_directories(onestore_contract INTERFACE core/include)

add_library(onestore_core STATIC
    core/os_core.c
    core/native/onenb_verify.c
    core/native/onenb_reloc.c
    core/native/onenb_image.c
    core/native/onenb_loader.c
    core/native/one_api.c
    core/os_json.c
    core/os_manifest.c
    core/os_package.c
    core/os_crc32.c
    core/os_sha256.c
    core/os_version.c)
target_link_libraries(onestore_core PUBLIC onestore_contract)
target_include_directories(onestore_core PRIVATE core)

add_library(onestore_cli STATIC ui/store_cli.c)
target_include_directories(onestore_cli PUBLIC ui PRIVATE core)
target_link_libraries(onestore_cli PUBLIC onestore_core)

option(ONESTORE_BUILD_SIM "Build the PC simulator and SDL platform" ON)
if(ONESTORE_BUILD_SIM)
    include(cmake/Dependencies.cmake)
    FetchContent_MakeAvailable(onestore_monocypher onestore_lua onestore_lvgl)
    set(ONESTORE_LUA_SOURCES
        lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject
        lopcodes lparser lstate lstring ltable ltm lundump lvm lzio
        lauxlib lbaselib lmathlib lstrlib ltablib)
    list(TRANSFORM ONESTORE_LUA_SOURCES
        PREPEND "${onestore_lua_SOURCE_DIR}/src/")
    list(TRANSFORM ONESTORE_LUA_SOURCES APPEND ".c")
    add_library(onestore_lua STATIC ${ONESTORE_LUA_SOURCES})
    target_include_directories(onestore_lua PUBLIC "${onestore_lua_SOURCE_DIR}/src")
    target_compile_definitions(onestore_lua PUBLIC LUA_32BITS=1)
    if(MINGW)
        # ELF callback frames do not provide Windows SEH unwind records.
        target_compile_definitions(onestore_lua PRIVATE __USE_MINGW_SETJMP_NON_SEH=1)
    endif()
    if(NOT MSVC)
        target_link_libraries(onestore_lua PUBLIC m)
    endif()

    file(GLOB_RECURSE ONESTORE_LVGL_SOURCES CONFIGURE_DEPENDS
        "${onestore_lvgl_SOURCE_DIR}/src/*.c")
    add_library(onestore_lvgl STATIC config/onestore_font_16.c ${ONESTORE_LVGL_SOURCES})
    target_include_directories(onestore_lvgl PUBLIC "${onestore_lvgl_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/config")
    target_compile_definitions(onestore_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE=1)
    add_library(onestore_crypto STATIC
        "${onestore_monocypher_SOURCE_DIR}/src/monocypher.c"
        "${onestore_monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c")
    target_include_directories(onestore_crypto PUBLIC
        "${onestore_monocypher_SOURCE_DIR}/src"
        "${onestore_monocypher_SOURCE_DIR}/src/optional")

    find_package(SDL2 CONFIG REQUIRED)
    find_package(CURL QUIET)
    if(CURL_FOUND)
        set(ONESTORE_CURL_TARGET CURL::libcurl)
    else()
        set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
        set(BUILD_LIBCURL_DOCS OFF CACHE BOOL "" FORCE)
        set(BUILD_MISC_DOCS OFF CACHE BOOL "" FORCE)
        set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
        set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
        set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
        set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
        set(CURL_ZLIB OFF CACHE BOOL "" FORCE)
        set(CURL_BROTLI OFF CACHE BOOL "" FORCE)
        set(CURL_ZSTD OFF CACHE BOOL "" FORCE)
        set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
        set(CURL_DISABLE_LDAP ON CACHE BOOL "" FORCE)
        if(WIN32)
            set(CURL_USE_SCHANNEL ON CACHE BOOL "" FORCE)
            set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
            set(USE_WIN32_IDN ON CACHE BOOL "" FORCE)
            set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
        endif()
        set(ONESTORE_SAVED_BUILD_TESTING "${BUILD_TESTING}")
        set(BUILD_TESTING OFF)
        FetchContent_MakeAvailable(onestore_curl)
        set(BUILD_TESTING "${ONESTORE_SAVED_BUILD_TESTING}")
        set(ONESTORE_CURL_TARGET CURL::libcurl_static)
    endif()
    add_library(onestore_pal_sdl STATIC pal/pal_sdl/pal_sdl.c
        pal/common/os_ed25519.c pal/common/os_native_log.c)
    target_include_directories(onestore_pal_sdl PUBLIC pal/pal_sdl PRIVATE pal/common)
    target_compile_definitions(onestore_pal_sdl PUBLIC SDL_MAIN_HANDLED)
    target_link_libraries(onestore_pal_sdl PUBLIC onestore_contract
        SDL2::SDL2 ${ONESTORE_CURL_TARGET} onestore_crypto)
    add_library(onestore_runtime STATIC runtime/os_lua_rt.c runtime/os_api_lua.c)
    target_include_directories(onestore_runtime PUBLIC runtime/include PRIVATE core core/native runtime)
    target_link_libraries(onestore_runtime PUBLIC onestore_core onestore_lua onestore_lvgl)
    add_executable(onesim sim/onesim.c sim/store_ui.c)
    target_include_directories(onesim PRIVATE sim core)
    target_link_libraries(onesim PRIVATE onestore_runtime onestore_pal_sdl)
    if(MINGW)
        target_link_options(onesim PRIVATE -municode)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(onenb_contract_test tests/onenb_contract_test.c)
    target_link_libraries(onenb_contract_test PRIVATE onestore_contract)
    add_test(NAME onenb_contract COMMAND onenb_contract_test)
    add_executable(onenb_verify_test tests/onenb_verify_test.c)
    target_include_directories(onenb_verify_test PRIVATE core)
    target_link_libraries(onenb_verify_test PRIVATE onestore_core)
    add_test(NAME onenb_verify COMMAND onenb_verify_test)
    add_executable(onenb_reloc_test tests/onenb_reloc_test.c)
    target_include_directories(onenb_reloc_test PRIVATE core/native)
    target_link_libraries(onenb_reloc_test PRIVATE onestore_core)
    add_test(NAME onenb_reloc COMMAND onenb_reloc_test)
    add_executable(onenb_reloc_file tests/onenb_reloc_file.c)
    target_include_directories(onenb_reloc_file PRIVATE core/native)
    target_link_libraries(onenb_reloc_file PRIVATE onestore_core)
    add_executable(onenb_image_test tests/onenb_image_test.c)
    target_include_directories(onenb_image_test PRIVATE core core/native)
    target_link_libraries(onenb_image_test PRIVATE onestore_core)
    add_test(NAME onenb_image COMMAND onenb_image_test)
    add_executable(onenb_api_test tests/onenb_api_test.c pal/common/os_native_log.c)
    target_include_directories(onenb_api_test PRIVATE core/native pal/common)
    target_link_libraries(onenb_api_test PRIVATE onestore_core)
    add_test(NAME onenb_api COMMAND onenb_api_test)
    add_executable(manifest_test tests/manifest_test.c)
    target_include_directories(manifest_test PRIVATE core)
    target_link_libraries(manifest_test PRIVATE onestore_core)
    add_test(NAME manifest COMMAND manifest_test)
    add_executable(core_test tests/core_test.c)
    target_include_directories(core_test PRIVATE core)
    target_link_libraries(core_test PRIVATE onestore_core)
    add_test(NAME core COMMAND core_test)
    add_executable(sha256_test tests/sha256_test.c)
    target_include_directories(sha256_test PRIVATE core)
    target_link_libraries(sha256_test PRIVATE onestore_core)
    add_test(NAME sha256 COMMAND sha256_test)
    if(ONESTORE_BUILD_SIM)
        add_executable(onesim_video_test tests/onesim_video_test.c)
        target_include_directories(onesim_video_test PRIVATE sim)
        target_compile_definitions(onesim_video_test PRIVATE SDL_MAIN_HANDLED)
        target_link_libraries(onesim_video_test PRIVATE SDL2::SDL2)
        add_test(NAME onesim_video COMMAND onesim_video_test)
        add_executable(onenb_verify_file tests/onenb_verify_file.c)
        target_include_directories(onenb_verify_file PRIVATE core/native)
        target_link_libraries(onenb_verify_file PRIVATE onestore_core onestore_pal_sdl)
        add_executable(onenb_loader_test tests/onenb_loader_test.c)
        target_include_directories(onenb_loader_test PRIVATE core/native)
        target_link_libraries(onenb_loader_test PRIVATE onestore_core onestore_pal_sdl)
        add_executable(onenb_runtime_test tests/onenb_runtime_test.c)
        target_link_libraries(onenb_runtime_test PRIVATE onestore_runtime onestore_pal_sdl)
        add_executable(pal_sdl_test tests/pal_sdl_test.c)
        target_link_libraries(pal_sdl_test PRIVATE onestore_pal_sdl)
        add_test(NAME pal_sdl COMMAND pal_sdl_test)
        add_executable(integration_harness tests/integration_harness.c)
        target_link_libraries(integration_harness PRIVATE onestore_core onestore_pal_sdl)
        add_executable(lua_rt_test tests/lua_rt_test.c)
        target_include_directories(lua_rt_test PRIVATE sim runtime core/native)
        target_link_libraries(lua_rt_test PRIVATE onestore_runtime onestore_pal_sdl)
        add_test(NAME lua_rt COMMAND lua_rt_test)
        add_executable(apps_test tests/apps_test.c)
        target_include_directories(apps_test PRIVATE runtime core/native)
        target_link_libraries(apps_test PRIVATE onestore_runtime onestore_pal_sdl)
        add_test(NAME apps COMMAND apps_test "${CMAKE_CURRENT_SOURCE_DIR}/apps")
        add_executable(offline_lcd_demo_test tests/offline_lcd_demo_test.c
            examples/offline_lcd_demo/main/demo.c
            examples/offline_lcd_demo/main/pal/scale.c sim/store_ui.c)
        target_include_directories(offline_lcd_demo_test PRIVATE
            examples/offline_lcd_demo/main sim core)
        target_link_libraries(offline_lcd_demo_test PRIVATE onestore_runtime onestore_pal_sdl)
        add_executable(onesim_integration_harness tests/onesim_integration_harness.c sim/store_ui.c)
        target_include_directories(onesim_integration_harness PRIVATE sim core)
        target_link_libraries(onesim_integration_harness PRIVATE onestore_runtime onestore_pal_sdl
            onestore_cli)
    endif()
endif()
