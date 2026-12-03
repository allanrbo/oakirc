cmake_minimum_required(VERSION 3.20)

project(oakirc VERSION 1.0.0 LANGUAGES CXX)

option(SUPERBUILD "Build dependencies first, then this project" ON)
option(ENABLE_SANITIZERS "Build project targets with address and undefined behavior sanitizers" OFF)
option(ENABLE_FUZZING "Build the Clang libFuzzer protocol target" OFF)

set(WX_VERSION 3.2.11)
set(WX_PREFIX "${CMAKE_BINARY_DIR}/wx-install")

if(SUPERBUILD)
    include(ExternalProject)

    # Select the native wxWidgets toolkit for this platform.
    set(WX_TOOLKIT gtk3)
    if(APPLE)
        set(WX_TOOLKIT osx_cocoa)
    elseif(WIN32)
        set(WX_TOOLKIT msw)
    endif()

    set(WX_BUILD_TYPE Release)
    if(NOT CMAKE_CONFIGURATION_TYPES AND CMAKE_BUILD_TYPE)
        set(WX_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
    endif()

    # Build a small static wxWidgets tailored to the client.
    ExternalProject_Add(wx
        URL https://github.com/wxWidgets/wxWidgets/releases/download/v${WX_VERSION}/wxWidgets-${WX_VERSION}.tar.bz2
        URL_HASH SHA256=6a129015bce2e914e4bf61ec4411854ad962801d47e92f2eb8340adb6a90af08
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        CMAKE_ARGS
            -DwxBUILD_SHARED=OFF
            -DwxBUILD_MONOLITHIC=OFF
            -DwxBUILD_LOCALES=OFF
            -DwxBUILD_SAMPLES=OFF
            -DwxBUILD_DEMOS=OFF
            -DwxBUILD_TESTS=OFF
            -DwxUSE_LIBJPEG=OFF
            -DwxUSE_LIBTIFF=OFF
            -DwxUSE_ADV=OFF
            -DwxUSE_AUI=OFF
            -DwxUSE_HELP=OFF
            -DwxUSE_HTML=OFF
            -DwxUSE_MEDIACTRL=OFF
            -DwxUSE_PROPGRID=OFF
            -DwxUSE_RIBBON=OFF
            -DwxUSE_RICHTEXT=OFF
            -DwxUSE_STC=OFF
            -DwxUSE_WEBVIEW=OFF
            -DwxUSE_WXHTML_HELP=OFF
            -DwxUSE_XRC=OFF
            -DwxUSE_LIBSDL=OFF
            -DwxUSE_LIBNOTIFY=ON
            -DwxUSE_LIBMSPACK=OFF
            -DwxUSE_LIBGNOMEVFS=OFF
            -DwxUSE_WEBREQUEST=OFF
            -DwxUSE_OPENGL=OFF
            -DwxUSE_SVG=OFF
            -DwxUSE_XML=OFF
            -DwxUSE_SOCKETS=ON
            -DwxUSE_SECRETSTORE=ON
            -DwxUSE_SPELLCHECK=OFF
            -DwxUSE_URL=OFF
            -DwxUSE_PROTOCOL=OFF
            -DwxUSE_FS_INET=OFF
            -DwxBUILD_TOOLKIT=${WX_TOOLKIT}
            -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR>
            -DCMAKE_BUILD_TYPE=${WX_BUILD_TYPE}
        INSTALL_DIR ${WX_PREFIX}
    )

    # Configure the application against the superbuild's wxWidgets install.
    set(PROJECT_SELF_BINARY_DIR "${CMAKE_BINARY_DIR}/project-build")
    set(PROJECT_SELF_ARGS
        -DSUPERBUILD=OFF
        -DCMAKE_PREFIX_PATH=${WX_PREFIX}
    )
    if(NOT CMAKE_CONFIGURATION_TYPES AND CMAKE_BUILD_TYPE)
        list(APPEND PROJECT_SELF_ARGS -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE})
    endif()
    if(OPENSSL_ROOT_DIR)
        list(APPEND PROJECT_SELF_ARGS -DOPENSSL_ROOT_DIR=${OPENSSL_ROOT_DIR})
    endif()
    if(ENABLE_SANITIZERS)
        list(APPEND PROJECT_SELF_ARGS -DENABLE_SANITIZERS=ON)
    endif()
    if(ENABLE_FUZZING)
        list(APPEND PROJECT_SELF_ARGS -DENABLE_FUZZING=ON)
    endif()

    ExternalProject_Add(project_self
        SOURCE_DIR ${CMAKE_SOURCE_DIR}
        BINARY_DIR ${PROJECT_SELF_BINARY_DIR}
        CMAKE_ARGS ${PROJECT_SELF_ARGS}
        BUILD_ALWAYS 1
        INSTALL_COMMAND ""
        DEPENDS wx
    )

    return()
endif()

# Configure the inner application build.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    add_compile_options(/W4 /permissive- /wd4100)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()
if(UNIX AND NOT APPLE AND CMAKE_BUILD_TYPE STREQUAL "Release")
    add_compile_options(-fstack-protector-strong -D_FORTIFY_SOURCE=2)
    add_link_options(-Wl,-z,relro,-z,now)
endif()
if(ENABLE_SANITIZERS AND NOT MSVC)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(wxWidgets CONFIG REQUIRED COMPONENTS core base net)
find_package(OpenSSL REQUIRED)

configure_file(src/version.h.in generated/version.h @ONLY)

# Keep protocol parsing and session state independently testable from the GUI.
add_library(ircprotocol
    src/ircmessage.cpp
    src/ircsession.cpp
    src/ircsession.h
    src/ircstate.h
    src/saslclient.cpp
    src/saslclient.h
    src/serverconfig.h
)

target_include_directories(ircprotocol PUBLIC src)
target_link_libraries(ircprotocol PUBLIC OpenSSL::Crypto)

# Keep local JSONL persistence portable and independently testable.
add_library(localhistory
    src/localhistory.cpp
    src/localhistory.h
)

target_include_directories(localhistory PUBLIC src)

add_executable(oakirc
    src/accountregistrationdialog.cpp
    src/accountregistrationdialog.h
    src/clientstate.h
    src/oakircframe.cpp
    src/oakircframe.h
    src/oakircframe_connection.cpp
    src/oakircframe_dialogs.cpp
    src/oakircframe_history.cpp
    src/oakircframe_input.cpp
    src/oakircframe_internal.h
    src/oakircframe_protocol.cpp
    src/oakircframe_view.cpp
    src/irctransport.cpp
    src/irctransport.h
    src/localhistoryworker.cpp
    src/localhistoryworker.h
    src/joinchanneldialog.cpp
    src/joinchanneldialog.h
    src/main.cpp
    src/serverdialog.cpp
    src/settingspage.cpp
    src/userinformationdialog.cpp
    src/userinformationdialog.h
    src/licenses.cpp
)

target_link_libraries(oakirc PRIVATE ircprotocol localhistory wx::core wx::base wx::net OpenSSL::SSL)
target_include_directories(oakirc PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
if(UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0)
    target_link_libraries(oakirc PRIVATE PkgConfig::GTK3)
endif()

# Add headless protocol tests and the optional Linux GUI integration tests.
include(CTest)
if(BUILD_TESTING)
    add_executable(ircmessage_test tests/ircmessage_test.cpp)
    target_link_libraries(ircmessage_test PRIVATE ircprotocol)
    add_test(NAME ircmessage_test COMMAND ircmessage_test)
    add_executable(ircsession_test tests/ircsession_test.cpp)
    target_link_libraries(ircsession_test PRIVATE ircprotocol)
    add_test(NAME ircsession_test COMMAND ircsession_test)
    add_executable(saslclient_test tests/saslclient_test.cpp)
    target_link_libraries(saslclient_test PRIVATE ircprotocol)
    add_test(NAME saslclient_test COMMAND saslclient_test)
    add_executable(localhistory_test tests/localhistory_test.cpp)
    target_link_libraries(localhistory_test PRIVATE localhistory)
    add_test(NAME localhistory_test COMMAND localhistory_test)
    if(ENABLE_FUZZING)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            message(FATAL_ERROR "ENABLE_FUZZING requires Clang")
        endif()
        add_executable(ircmessage_fuzz tests/ircmessage_fuzz.cpp)
        target_link_libraries(ircmessage_fuzz PRIVATE ircprotocol)
        target_compile_options(ircmessage_fuzz PRIVATE -fsanitize=fuzzer)
        target_link_options(ircmessage_fuzz PRIVATE -fsanitize=fuzzer)
    endif()
    if(UNIX AND NOT APPLE)
        find_package(Python3 COMPONENTS Interpreter)
        find_program(XVFB_RUN xvfb-run)
        find_program(XDOTOOL xdotool)
        find_program(IMAGEMAGICK_IMPORT import)
        find_program(TESSERACT tesseract)
        find_program(XPROP xprop)
        find_program(OPENSSL_EXECUTABLE openssl)
        if(Python3_Interpreter_FOUND AND XVFB_RUN AND XDOTOOL AND IMAGEMAGICK_IMPORT AND TESSERACT)
            add_library(slow_resolver SHARED tests/slow_resolver.cpp)
            add_library(stalled_connect SHARED tests/stalled_connect.cpp)
            target_link_libraries(stalled_connect PRIVATE ${CMAKE_DL_LIBS})
            add_test(
                NAME protocol_integration_test
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/protocol_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(protocol_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME protocol_trace_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/protocol_trace_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(protocol_trace_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME history_reconnect_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/history_reconnect_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(history_reconnect_integration_test PROPERTIES TIMEOUT 30)
            add_test(
                NAME history_unread_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/history_unread_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(history_unread_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME history_checkpoint_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/history_checkpoint_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(history_checkpoint_integration_test PROPERTIES TIMEOUT 30)
            add_test(
                NAME large_channel_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/large_channel_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(large_channel_integration_test PROPERTIES TIMEOUT 30)
            add_test(
                NAME flood_control_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/flood_control_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(flood_control_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME ipv6_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/ipv6_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(ipv6_integration_test PROPERTIES TIMEOUT 15)
            add_test(
                NAME malformed_config_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/malformed_config_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(malformed_config_integration_test PROPERTIES TIMEOUT 15)
            add_test(
                NAME profile_lock_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/profile_lock_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(profile_lock_integration_test PROPERTIES TIMEOUT 15)
            add_test(
                NAME proxy_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/proxy_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(proxy_integration_test PROPERTIES TIMEOUT 20)
            if(OPENSSL_EXECUTABLE)
                add_test(
                    NAME tls_integration_test
                    COMMAND ${Python3_EXECUTABLE}
                            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tls_integration_test.py
                            $<TARGET_FILE:oakirc>
                )
                set_tests_properties(tls_integration_test PROPERTIES TIMEOUT 35)
            endif()
            add_test(
                NAME local_history_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/local_history_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(local_history_integration_test PROPERTIES TIMEOUT 30)
            add_test(
                NAME scrollback_window_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/scrollback_window_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(scrollback_window_integration_test PROPERTIES TIMEOUT 30)
            add_test(
                NAME direct_message_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/direct_message_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(direct_message_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME account_registration_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/account_registration_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(account_registration_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME channel_list_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/channel_list_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(channel_list_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME topic_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/topic_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(topic_integration_test PROPERTIES TIMEOUT 20)
            foreach(AUTOSCROLL_SCENARIO stability unread send)
                add_test(
                    NAME autoscroll_${AUTOSCROLL_SCENARIO}_integration_test
                    COMMAND ${Python3_EXECUTABLE}
                            ${CMAKE_CURRENT_SOURCE_DIR}/tests/autoscroll_integration_test.py
                            $<TARGET_FILE:oakirc>
                            ${AUTOSCROLL_SCENARIO}
                )
                set_tests_properties(
                    autoscroll_${AUTOSCROLL_SCENARIO}_integration_test PROPERTIES TIMEOUT 20)
            endforeach()
            add_test(
                NAME startup_selection_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/startup_selection_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(startup_selection_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME pong_timeout_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/pong_timeout_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(pong_timeout_integration_test PROPERTIES TIMEOUT 45)
            add_test(
                NAME dns_shutdown_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/dns_shutdown_integration_test.py
                        $<TARGET_FILE:oakirc>
                        $<TARGET_FILE:slow_resolver>
            )
            set_tests_properties(dns_shutdown_integration_test PROPERTIES TIMEOUT 15)
            add_test(
                NAME tcp_connect_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/tcp_connect_integration_test.py
                        $<TARGET_FILE:oakirc>
                        $<TARGET_FILE:stalled_connect>
            )
            set_tests_properties(tcp_connect_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME window_layout_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/window_layout_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(window_layout_integration_test PROPERTIES TIMEOUT 20)
            add_test(
                NAME search_history_integration_test
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/tests/search_history_integration_test.py
                        $<TARGET_FILE:oakirc>
            )
            set_tests_properties(search_history_integration_test PROPERTIES TIMEOUT 25)
            if(XPROP)
                add_test(
                    NAME application_identity_integration_test
                    COMMAND ${Python3_EXECUTABLE}
                            ${CMAKE_CURRENT_SOURCE_DIR}/tests/application_identity_integration_test.py
                            $<TARGET_FILE:oakirc>
                )
                set_tests_properties(application_identity_integration_test PROPERTIES TIMEOUT 15)
            endif()
        endif()
    endif()
endif()

# Install native macOS bundle resources.
if(APPLE)
    configure_file(Info.plist.in Info.plist @ONLY)
    target_sources(oakirc PRIVATE graphics/appicon/icon.icns)
    set_source_files_properties(graphics/appicon/icon.icns PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    set_target_properties(oakirc PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
        MACOSX_BUNDLE_ICON_FILE icon.icns
    )
    set(CPACK_PACKAGE_FILE_NAME "${CMAKE_PROJECT_NAME}-${PROJECT_VERSION}-macOS-${CMAKE_SYSTEM_PROCESSOR}")
    install(TARGETS oakirc BUNDLE DESTINATION .)
endif()

# Configure the native Windows executable and static runtime linkage.
if(WIN32)
    target_sources(oakirc PRIVATE graphics/appicon/app.rc)
    target_include_directories(oakirc PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/graphics/appicon
    )

    target_link_options(oakirc PRIVATE -static -static-libgcc -static-libstdc++)

    set_target_properties(oakirc PROPERTIES
        WIN32_EXECUTABLE TRUE
    )
    set(CPACK_PACKAGE_FILE_NAME "${CMAKE_PROJECT_NAME}-${PROJECT_VERSION}-Windows-${CMAKE_SYSTEM_PROCESSOR}")
endif()

# Install Unix-like command-line executables outside macOS bundles.
if(NOT APPLE)
    install(TARGETS oakirc RUNTIME DESTINATION bin)
endif()

# Install application and statically linked wxWidgets license documents.
install(FILES LICENSE README.md DESTINATION share/doc/oakirc)
install(FILES
    licenses/wxWindows-Library-Licence-3.1.txt
    licenses/LGPL-2.0.txt
    licenses/NanoSVG.txt
    DESTINATION share/doc/oakirc/licenses
)

# Install Linux desktop integration and Debian package metadata.
if(UNIX AND NOT APPLE)
    set(CPACK_PACKAGE_FILE_NAME "${CMAKE_PROJECT_NAME}-${PROJECT_VERSION}-Linux-${CMAKE_SYSTEM_PROCESSOR}")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_ARCHITECTURE ${CMAKE_SYSTEM_PROCESSOR})
    set(CPACK_DEBIAN_PACKAGE_SECTION net)
    install(FILES oakirc.desktop DESTINATION share/applications)
    install(FILES oakirc.metainfo.xml DESTINATION share/metainfo)
    install(FILES graphics/appicon/icon_256x256.png
        DESTINATION share/icons/hicolor/256x256/apps
        RENAME oakirc.png
    )
endif()

# Define package metadata shared by all CPack generators.
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "IRCv3 desktop client")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Allan Riordan Boll")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}")
set(CPACK_PACKAGE_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(CPACK_PACKAGE_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(CPACK_PACKAGE_VERSION_PATCH ${PROJECT_VERSION_PATCH})
set(CPACK_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE
    GROUP_READ GROUP_EXECUTE
    WORLD_READ WORLD_EXECUTE
)
set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
endif()

include(CPack)
