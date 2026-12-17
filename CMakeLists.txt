cmake_minimum_required(VERSION 3.20)
project(AutoSZUWeb VERSION 1.5.2 LANGUAGES CXX)

set(AUTOSZUWEB_UPDATE_KEY "$ENV{AUTOSZUWEB_UPDATE_KEY}" CACHE STRING "Ed25519 release public key, 64 hexadecimal characters")
if(AUTOSZUWEB_UPDATE_KEY)
    string(LENGTH "${AUTOSZUWEB_UPDATE_KEY}" key_length)
    if(NOT key_length EQUAL 64 OR NOT AUTOSZUWEB_UPDATE_KEY MATCHES "^[0-9a-fA-F]+$")
        message(FATAL_ERROR "Invalid Ed25519 release public key")
    endif()
endif()
if(DEFINED ENV{GITHUB_REF_TYPE} AND "$ENV{GITHUB_REF_TYPE}" STREQUAL "tag")
    if(NOT "$ENV{GITHUB_REF_NAME}" STREQUAL "v${PROJECT_VERSION}" OR (WIN32 AND NOT AUTOSZUWEB_UPDATE_KEY))
        message(FATAL_ERROR "Release tag, version and update signing configuration must match")
    endif()
endif()
configure_file(include/build_version.h.in generated/build_version.h @ONLY)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(AUTOSZUWEB_BUILD_TESTS "Build platform and logic tests" ON)

set(AUTOSZUWEB_CORE_SOURCES
    src/cli.cpp
    src/config.cpp
    src/internal/credential_crypto.cpp
    src/platform_support.cpp
    src/runtime.cpp
    src/sys.cpp
    src/uninstall.cpp
    src/update_manifest.cpp
    src/user_data.cpp
)

set(AUTOSZUWEB_APP_SOURCES
    src/AutoSZUWeb.cpp
    src/commands.cpp
    src/global_cli.cpp
    src/resident.cpp
    src/web.cpp
    src/srun.cpp
    src/update_client.cpp
    src/update_install.cpp
)

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

add_library(AutoSZUWebCore STATIC ${AUTOSZUWEB_CORE_SOURCES})
target_include_directories(AutoSZUWebCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(AutoSZUWebCore PUBLIC ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(AutoSZUWebCore PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/internal)
target_compile_features(AutoSZUWebCore PUBLIC cxx_std_17)
# Core 使用 nlohmann/json（config.cpp）。MSYS2 环境没有 CMake 配置包，
# 头文件位于编译器默认包含路径；其余环境在找到配置包时链接目标以获得包含路径。
find_package(nlohmann_json CONFIG QUIET)
if(nlohmann_json_FOUND)
    target_link_libraries(AutoSZUWebCore PUBLIC nlohmann_json::nlohmann_json)
endif()

if(WIN32)
    target_sources(AutoSZUWebCore PRIVATE
        src/windows/ui.cpp
        src/windows/sys.cpp
        src/windows/file_path.cpp
        src/windows/network.cpp
        src/windows/single_instance.cpp)
    target_include_directories(AutoSZUWebCore PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(MINGW AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/lib/libcrypto.a")
        target_link_libraries(AutoSZUWebCore PUBLIC
            "${CMAKE_CURRENT_SOURCE_DIR}/lib/libcrypto.a")
    else()
        find_package(OpenSSL REQUIRED)
        target_link_libraries(AutoSZUWebCore PUBLIC OpenSSL::Crypto)
    endif()
    target_link_libraries(AutoSZUWebCore PUBLIC ws2_32 crypt32 bcrypt shell32)
elseif(APPLE)
    target_sources(AutoSZUWebCore PRIVATE
        src/macos/ui.mm
        src/macos/sys.cpp
        src/macos/file_path.cpp
        src/posix/cli_terminal.cpp
        src/posix/network.cpp
        src/posix/single_instance.cpp)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(AutoSZUWebCore PUBLIC
        OpenSSL::Crypto "-framework Security" "-framework Cocoa")
elseif(UNIX AND AUTOSZUWEB_BUILD_TESTS)
    target_sources(AutoSZUWebCore PRIVATE
        src/linux/ui.cpp
        src/linux/sys.cpp
        src/linux/file_path.cpp
        src/posix/cli_terminal.cpp
        src/posix/network.cpp
        src/posix/single_instance.cpp)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(AutoSZUWebCore PUBLIC OpenSSL::Crypto)
else()
    message(FATAL_ERROR "AutoSZUWeb supports Windows and macOS; Linux is available only for tests")
endif()

if(WIN32 OR APPLE)
    if(WIN32)
        add_executable(AutoSZUWebLauncher src/windows/cli_launcher.cpp)
        if(MINGW)
            target_link_options(AutoSZUWebLauncher PRIVATE -static -mconsole -s)
        endif()
        set(ICO_ICO "${CMAKE_CURRENT_SOURCE_DIR}/ico/ynz[256x256].ico")
        set(ICO_RC "${CMAKE_CURRENT_BINARY_DIR}/generated/ico-$<CONFIG>.rc")
        configure_file(res/ico.rc.in generated/ico.rc @ONLY)
        file(GENERATE OUTPUT "${ICO_RC}" INPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/ico.rc")
    endif()
    if(WIN32 AND MINGW)
        set(ICO_OBJ "${CMAKE_CURRENT_BINARY_DIR}/ico.o")
        add_custom_command(
            OUTPUT "${ICO_OBJ}"
            COMMAND windres "${ICO_RC}" -o "${ICO_OBJ}"
            DEPENDS "${ICO_RC}" "${ICO_ICO}" AutoSZUWebLauncher
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMENT "Embedding Windows icon, version and console launcher"
            VERBATIM
        )
        list(APPEND AUTOSZUWEB_APP_SOURCES "${ICO_OBJ}")
    elseif(WIN32)
        list(APPEND AUTOSZUWEB_APP_SOURCES "${ICO_RC}")
    endif()

    if(APPLE)
        add_executable(AutoSZUWeb MACOSX_BUNDLE ${AUTOSZUWEB_APP_SOURCES})
    else()
        add_executable(AutoSZUWeb ${AUTOSZUWEB_APP_SOURCES})
    endif()

    target_include_directories(AutoSZUWeb PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(AutoSZUWeb PRIVATE AutoSZUWebCore)

    if(WIN32)
        add_dependencies(AutoSZUWeb AutoSZUWebLauncher)
        target_sources(AutoSZUWeb PRIVATE
            src/windows/update.cpp src/windows/update_http.cpp src/windows/global_cli.cpp)
        target_link_libraries(AutoSZUWeb PRIVATE version winhttp)
        target_compile_definitions(AutoSZUWeb PRIVATE CURL_STATICLIB)
        target_link_directories(AutoSZUWeb PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/lib)
        if(MINGW)
            target_link_options(AutoSZUWeb PRIVATE -static -mwindows)
        endif()
        target_link_libraries(AutoSZUWeb PRIVATE
            curl ssl crypto
            nghttp2 nghttp3 ngtcp2 ngtcp2_crypto_libressl
            ssh2 z zstd brotlidec brotlicommon psl
            ws2_32 crypt32 bcrypt wldap32 iphlpapi secur32 shell32
        )
    elseif(APPLE)
        target_sources(AutoSZUWeb PRIVATE
            src/update_http.cpp src/macos/update_notice.cpp src/macos/global_cli.cpp)
        find_package(CURL REQUIRED)
        find_package(OpenSSL REQUIRED)
        find_package(nlohmann_json CONFIG REQUIRED)
        target_link_libraries(AutoSZUWeb PRIVATE
            CURL::libcurl OpenSSL::SSL OpenSSL::Crypto nlohmann_json::nlohmann_json
            "-framework Cocoa" "-framework Security"
        )
        configure_file(
            ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in
            ${CMAKE_CURRENT_BINARY_DIR}/Info.plist
            @ONLY
        )
        set_target_properties(AutoSZUWeb PROPERTIES
            MACOSX_BUNDLE TRUE
            MACOSX_BUNDLE_GUI_IDENTIFIER com.autoszuweb.AutoSZUWeb
            MACOSX_BUNDLE_BUNDLE_NAME AutoSZUWeb
            MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_BINARY_DIR}/Info.plist
            XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
        )
    endif()
endif()

if(AUTOSZUWEB_BUILD_TESTS)
    enable_testing()
    add_executable(AutoSZUWebTests tests/test_main.cpp)
    target_link_libraries(AutoSZUWebTests PRIVATE AutoSZUWebCore)
    if(APPLE)
        add_executable(AutoSZUWebMacUITests
            tests/mac_ui_test.mm
            src/macos/ui.mm)
        target_include_directories(AutoSZUWebMacUITests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(AutoSZUWebMacUITests PRIVATE "-framework Cocoa")
        add_test(NAME AutoSZUWebMacUITests COMMAND AutoSZUWebMacUITests)
        set_tests_properties(AutoSZUWebMacUITests PROPERTIES TIMEOUT 15)
    endif()
    if(WIN32)
        target_link_directories(AutoSZUWebTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/lib)
        if(MINGW)
            target_link_options(AutoSZUWebTests PRIVATE -static)
        endif()
    endif()
    add_test(NAME AutoSZUWebTests COMMAND AutoSZUWebTests)
endif()
