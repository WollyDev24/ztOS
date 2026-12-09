cmake_minimum_required(VERSION 3.21)
project(ztcord VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(ZRN_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/zrn-sdk" CACHE PATH "zrn-sdk checkout")
if(NOT EXISTS "${ZRN_SDK_DIR}/zrnapp/CMakeLists.txt")
	message(FATAL_ERROR "zrn-sdk not found at ${ZRN_SDK_DIR} (set ZRN_SDK_DIR)")
endif()

# zrnapp builds zrnui as well
add_subdirectory(${ZRN_SDK_DIR}/zrnapp ${CMAKE_BINARY_DIR}/zrnapp)

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)

pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(JANSSON REQUIRED IMPORTED_TARGET jansson)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)
pkg_check_modules(WEBP REQUIRED IMPORTED_TARGET libwebp)
pkg_check_modules(WEBPDEMUX REQUIRED IMPORTED_TARGET libwebpdemux)
pkg_check_modules(AVFORMAT REQUIRED IMPORTED_TARGET libavformat)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec)
pkg_check_modules(SWSCALE REQUIRED IMPORTED_TARGET libswscale)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil)
pkg_check_modules(JPEG IMPORTED_TARGET libjpeg)

find_library(GIF_LIBRARY NAMES gif REQUIRED)
find_path(GIF_INCLUDE_DIR NAMES gif_lib.h REQUIRED)

set(ZTCORD_SOURCES
	src/main.c
	src/app.c
	src/util.c
	src/store.c
	src/model.c
	src/markdown.c
	src/mock.c
	src/theme.c
	src/headless.c
	src/net/http.c
	src/net/rate_limit.c
	src/net/gateway_fsm.c
	src/net/gateway.c
	src/net/rest.c
	src/net/discord_parse.c
	src/media/cache.c
	src/media/image.c
	src/media/worker.c
	src/media/video.c
	src/media/picker.c
	src/ui/widgets.c
	src/ui/login.c
	src/ui/main_pivot.c
	src/ui/channel_list.c
	src/ui/chat.c
	src/ui/media_viewer.c
	src/ui/video_page.c
	src/ui/picker.c
	src/ui/context.c
	src/ui/attachments.c
)

add_executable(ztcord ${ZTCORD_SOURCES})

target_include_directories(ztcord PRIVATE
	src
	src/net
	src/media
	src/ui)

target_compile_definitions(ztcord PRIVATE
	_GNU_SOURCE
	ZTCORD_VERSION="${PROJECT_VERSION}"
	ZTCORD_DEFAULT_FONT_DIR="${ZRN_SDK_DIR}/zrnui/fonts/selawik")

target_link_libraries(ztcord PRIVATE
	zrnapp::zrnapp
	zrnui::zrnui
	PkgConfig::CURL
	PkgConfig::JANSSON
	PkgConfig::PNG
	PkgConfig::WEBP
	PkgConfig::WEBPDEMUX
	PkgConfig::AVFORMAT
	PkgConfig::AVCODEC
	PkgConfig::SWSCALE
	PkgConfig::AVUTIL
	Threads::Threads
	${GIF_LIBRARY}
	m)

if(JPEG_FOUND)
	target_link_libraries(ztcord PRIVATE PkgConfig::JPEG)
	target_compile_definitions(ztcord PRIVATE ZTCORD_HAVE_JPEG=1)
endif()

target_include_directories(ztcord PRIVATE ${GIF_INCLUDE_DIR})

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
	target_compile_options(ztcord PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# The store builds with ZRN_SDK_DIR and turns the tests off.
option(ZTCORD_BUILD_TESTS "Build ztCord unit tests" ON)
if(ZTCORD_BUILD_TESTS)
	enable_testing()
	add_subdirectory(tests)
endif()

# The binary looks for theme.ini beside itself, so a build tree is usable
# without an install step and a packaged tree needs no environment.
add_custom_command(TARGET ztcord POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different
	        ${CMAKE_CURRENT_SOURCE_DIR}/packaging/theme.ini
	        $<TARGET_FILE_DIR:ztcord>/theme.ini
	VERBATIM)

include(GNUInstallDirs)
install(TARGETS ztcord RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/theme.ini
        DESTINATION ${CMAKE_INSTALL_DATADIR}/ztcord)
install(FILES packaging/ztcord.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES icon.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
        RENAME ztcord.svg)
install(DIRECTORY fixtures/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/ztcord/fixtures
        FILES_MATCHING PATTERN "*.png" PATTERN "*.gif" PATTERN "*.mp4" PATTERN "*.webp")

# A quick way to look at the very same tree the headless tests see.
add_custom_target(render-smoke
	COMMAND ztcord --headless --render ${CMAKE_CURRENT_SOURCE_DIR}/out/smoke.png
	DEPENDS ztcord
	COMMENT "Render the empty shell to out/smoke.png")
