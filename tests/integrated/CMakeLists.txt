cmake_minimum_required(VERSION 3.16)
project(sddm-gnome-integrated-test CXX C)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)

if(NOT DEFINED FORK_SRC)
    message(FATAL_ERROR "FORK_SRC must point at the fork dev tree (fork/work/dev)")
endif()

find_package(Qt6 REQUIRED COMPONENTS Core)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED gio-unix-2.0)

add_executable(sddm-gnome-integrated-test
    integrated_main.cpp
    ${FORK_SRC}/src/daemon/GnomeCompatBridge.cpp
    ${FORK_SRC}/src/daemon/gnome/gnome-compat.c
    ${FORK_SRC}/src/daemon/gnome/gnome-worker.c)
target_compile_definitions(sddm-gnome-integrated-test PRIVATE COMPAT_TESTING)
target_include_directories(sddm-gnome-integrated-test PRIVATE
    ${FORK_SRC}/src/daemon
    ${GIO_INCLUDE_DIRS})
set_source_files_properties(
    ${FORK_SRC}/src/daemon/gnome/gnome-compat.c
    ${FORK_SRC}/src/daemon/gnome/gnome-worker.c
    PROPERTIES LANGUAGE C)
target_link_libraries(sddm-gnome-integrated-test
    Qt6::Core ${GIO_LIBRARIES} pam pthread)
