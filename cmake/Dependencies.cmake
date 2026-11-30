include(FetchContent)

FetchContent_Declare(onestore_lua
    URL https://www.lua.org/ftp/lua-5.3.6.tar.gz
    URL_HASH SHA256=fc5fd69bb8736323f026672b1b7235da613d7177e72558893a0bdcd320466d60
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(onestore_lvgl
    URL https://codeload.github.com/lvgl/lvgl/tar.gz/4495f428630cc1741bd8bfd977f080e8460e8e8d
    URL_HASH SHA256=941745f04347ed881e65aec65fb0327bca72be5e6cc11474e4127df82ee185fd
    SOURCE_SUBDIR onestore-no-cmake
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(onestore_monocypher
    URL https://codeload.github.com/LoupVaillant/Monocypher/tar.gz/refs/tags/4.0.2
    URL_HASH SHA256=bc1ca30b1b2654e4e7daf2492c0d204200e55137f23fda6b7142fd7d523bd6b4
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(onestore_curl
    URL https://curl.se/download/curl-8.23.0.tar.xz
    URL_HASH SHA256=8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
