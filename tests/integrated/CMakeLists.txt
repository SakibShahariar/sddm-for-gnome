cmake_minimum_required(VERSION 3.16)
project(sddm-gnome-integrated-test CXX C)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)

if(NOT DEFINED FORK_SRC)
    message(FATAL_ERROR "FORK_SRC must point at the fork dev tree (fork/work/dev)")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core DBus Network Qml)
# (DBus needed by GnomeCompatBridge.cpp's DaemonApp/SeatManager includes)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED gio-unix-2.0)
pkg_check_modules(XAU REQUIRED xau)

# Stub Constants.h: LIBEXEC_INSTALL_DIR = this build dir, where the
# test sddm-helper below is placed (Auth spawns $LIBEXEC/sddm-helper).
set(TEST_LIBEXEC_DIR "${CMAKE_CURRENT_BINARY_DIR}")
configure_file(Constants.h.in Constants.h @ONLY)
set(STUB_DIR "${CMAKE_CURRENT_BINARY_DIR}")

set(AUTH_SOURCES
    ${FORK_SRC}/src/auth/Auth.cpp
    ${FORK_SRC}/src/auth/AuthRequest.cpp
    ${FORK_SRC}/src/auth/AuthPrompt.cpp
    ${FORK_SRC}/src/common/SafeDataStream.cpp)

add_executable(sddm-gnome-integrated-test
    integrated_main.cpp
    ${FORK_SRC}/src/daemon/GnomeCompatBridge.cpp
    ${FORK_SRC}/src/daemon/gnome/gnome-compat.c
    ${AUTH_SOURCES})
target_compile_definitions(sddm-gnome-integrated-test PRIVATE COMPAT_TESTING)
target_include_directories(sddm-gnome-integrated-test PRIVATE
    ${STUB_DIR}
    ${FORK_SRC}/src/daemon
    ${FORK_SRC}/src/auth
    ${FORK_SRC}/src/common
    ${GIO_INCLUDE_DIRS})
set_source_files_properties(
    ${FORK_SRC}/src/daemon/gnome/gnome-compat.c
    PROPERTIES LANGUAGE C)
target_link_libraries(sddm-gnome-integrated-test
    Qt6::Core Qt6::DBus Qt6::Network Qt6::Qml ${GIO_LIBRARIES} pam pthread)

# Focused unit tests for the WaylandHelper /proc state parser (#7).
add_executable(procstat-test procstat_test.cpp)
target_include_directories(procstat-test PRIVATE ${FORK_SRC}/src/helper)
target_link_libraries(procstat-test Qt6::Core)

# Test sddm-helper (real helper sources + COMPAT_TESTING fake backend).
add_executable(sddm-helper
    ${FORK_SRC}/src/common/Configuration.cpp
    ${FORK_SRC}/src/common/ConfigReader.cpp
    ${FORK_SRC}/src/common/SafeDataStream.cpp
    ${FORK_SRC}/src/common/XAuth.cpp
    ${FORK_SRC}/src/common/SignalHandler.cpp
    ${FORK_SRC}/src/common/VirtualTerminal.cpp
    ${AUTH_SOURCES}
    ${FORK_SRC}/src/helper/Backend.cpp
    ${FORK_SRC}/src/helper/HelperApp.cpp
    ${FORK_SRC}/src/helper/UserSession.cpp
    ${FORK_SRC}/src/helper/backend/PamHandle.cpp
    ${FORK_SRC}/src/helper/backend/PamBackend.cpp)
target_compile_definitions(sddm-helper PRIVATE COMPAT_TESTING)
target_include_directories(sddm-helper PRIVATE
    ${STUB_DIR}
    ${FORK_SRC}/src/helper
    ${FORK_SRC}/src/helper/backend
    ${FORK_SRC}/src/auth
    ${FORK_SRC}/src/common)
target_link_libraries(sddm-helper
    Qt6::Core Qt6::Network Qt6::Qml pam ${XAU_LIBRARIES})
