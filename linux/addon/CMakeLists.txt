# 非官方的 Linux 移植，與上游無關。
cmake_minimum_required(VERSION 3.21)
project(fcitx5-shanjie VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Fcitx5Core 5.1 REQUIRED)
find_package(Fcitx5Module REQUIRED COMPONENTS Notifications)
find_package(CURL 7.85 REQUIRED)  # CURLOPT_PROTOCOLS_STR
include(GNUInstallDirs)

# 核心不在這裡編：先跑 linux/scripts/stage.sh，產生 lib/libcore.a、include/shanjie.h、share/fcitx5-shanjie/。
set(SHANJIE_STAGE "${CMAKE_CURRENT_SOURCE_DIR}/../build/stage" CACHE PATH "linux/scripts/stage.sh 的輸出目錄")
if(NOT EXISTS "${SHANJIE_STAGE}/lib/libcore.a")
  message(FATAL_ERROR "${SHANJIE_STAGE}/lib/libcore.a 不存在；先跑 linux/scripts/stage.sh")
endif()

set(SHANJIE_DATADIR "${CMAKE_INSTALL_DATADIR}/fcitx5-shanjie")
set(SHANJIE_DEFAULT_DATADIR "${CMAKE_INSTALL_PREFIX}/${SHANJIE_DATADIR}"
    CACHE PATH "環境變數 FCITX5_SHANJIE_DATADIR 沒設時使用的資料目錄")

add_library(shanjie_core STATIC IMPORTED)
set_target_properties(shanjie_core PROPERTIES
  IMPORTED_LOCATION "${SHANJIE_STAGE}/lib/libcore.a"
  INTERFACE_INCLUDE_DIRECTORIES "${SHANJIE_STAGE}/include")

find_package(Threads REQUIRED)
add_library(shanjie MODULE src/shanjie.cpp src/update.cpp)
target_link_libraries(shanjie PRIVATE Fcitx5::Core Fcitx5::Module::Notifications CURL::libcurl shanjie_core Threads::Threads
                      ${CMAKE_DL_LIBS} m)
target_compile_definitions(shanjie PRIVATE SHANJIE_DEFAULT_DATADIR="${SHANJIE_DEFAULT_DATADIR}"
                           SHANJIE_VERSION="${PROJECT_VERSION}")
# 查更新只在發版的建置打開（deb 與 flatpak 的打包腳本）；自己從原始碼編的是開發版，不連網（官方 install-and-update.md §3.1）。
option(SHANJIE_RELEASE_BUILD "發版建置：每天到 GitHub 檢查有沒有新版本" OFF)
if(SHANJIE_RELEASE_BUILD)
  target_compile_definitions(shanjie PRIVATE SHANJIE_RELEASE_BUILD)
endif()
target_compile_options(shanjie PRIVATE -Wall -Wextra)
# 只匯出 fcitx5 要找的進入點；核心的 Rust 符號不外露。
target_link_options(shanjie PRIVATE "LINKER:--exclude-libs,ALL" "LINKER:--as-needed")
set_target_properties(shanjie PROPERTIES PREFIX "")

set(SHANJIE_SANITIZE "" CACHE STRING "address 或 thread；給第 4 步卸載測試用")
if(SHANJIE_SANITIZE)
  target_compile_options(shanjie PRIVATE -fsanitize=${SHANJIE_SANITIZE} -fno-omit-frame-pointer)
  target_link_options(shanjie PRIVATE -fsanitize=${SHANJIE_SANITIZE})
endif()

install(TARGETS shanjie DESTINATION "${CMAKE_INSTALL_LIBDIR}/fcitx5")
install(DIRECTORY "${SHANJIE_STAGE}/share/fcitx5-shanjie/" DESTINATION "${SHANJIE_DATADIR}")
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/../settings/fcitx5-shanjie-settings" DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../settings/org.fcitx.Fcitx5.Addon.Shanjie.Settings.desktop"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
# 版本號只寫在上面的 project()：裝出去的登記檔在這裡補上 Version=，repo 裡的登記檔不寫（測試直接用 repo 那一份）。
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS data/shanjie-addon.conf)
file(READ data/shanjie-addon.conf SHANJIE_ADDON_CONF)
string(REPLACE "Category=InputMethod\n" "Category=InputMethod\nVersion=${PROJECT_VERSION}\n" SHANJIE_ADDON_CONF "${SHANJIE_ADDON_CONF}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/shanjie-addon.conf" "${SHANJIE_ADDON_CONF}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/shanjie-addon.conf" RENAME shanjie.conf DESTINATION "${CMAKE_INSTALL_DATADIR}/fcitx5/addon")
install(FILES data/shanjie-im.conf RENAME shanjie.conf DESTINATION "${CMAKE_INSTALL_DATADIR}/fcitx5/inputmethod")
