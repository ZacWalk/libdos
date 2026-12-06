cmake_minimum_required(VERSION 3.24)

# apps/demu/lib-omf.c and ddc, the C compiler demu embeds, are C; everything
# else is C++.
project(libdos LANGUAGES C CXX VERSION 1.0.0)

# Windows through MSVC, Linux through GCC: what src/host/, apps/demu/ and
# apps/dimg/ have been written for.
if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "On Windows libdos builds with MSVC.")
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "libdos builds on Windows, Linux, and macOS.")
endif()

# A project that embeds libdos gets the libraries; the executables are built
# when libdos is the top-level project. Only demu needs the C compiler and only
# dui the platform layer, so nothing else fetches them.
option(LIBDOS_BUILD_TOOLS "Build demu, the command line runner and test suite (fetches ddc)" ${PROJECT_IS_TOP_LEVEL})
option(LIBDOS_BUILD_APP "Build dui, the windowed app (fetches libdesktop)" ${PROJECT_IS_TOP_LEVEL})

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Set before the dependencies are pulled in, so they are built the same way.
if(MSVC)
    # Statically linked CRT, so the executables run with no redistributable.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    set(CMAKE_C_FLAGS_DEBUG "/Od /Zi /RTC1 /D_DEBUG")
    set(CMAKE_C_FLAGS_RELEASE "/O2 /Ob2 /Oi /Gy /Zi /DNDEBUG")
    set(CMAKE_CXX_FLAGS_DEBUG "/Od /Zi /RTC1 /D_DEBUG")
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /Ob2 /Oi /Ot /Gy /Zi /DNDEBUG")

    # RelWithDebInfo defaults to /Ob1 under MSVC; replace with /Ob2 rather than
    # appending (which triggers D9025) so full inlining applies across deps too.
    foreach(lang IN ITEMS C CXX)
        string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
            CMAKE_${lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${lang}_FLAGS_RELWITHDEBINFO}")
    endforeach()
else()
    # Release is CMake's -O3. Debug checks what MSVC's Debug library checks -
    # an index past the end - with libstdc++'s assertions.
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

if(LIBDOS_BUILD_TOOLS OR LIBDOS_BUILD_APP)
    # cmake/dd-dependencies.json pins libdesktop and ddc. A sibling checkout
    # beside this one - ../libdesktop, ../ddc - is built instead of the pin
    # when there is one, so a green local build says nothing about the pin.
    option(DD_SIBLINGS
        "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
    include(FetchContent)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
    set(libdos_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")
endif()

if(LIBDOS_BUILD_APP)
    dd_dependency_arguments("${libdos_dependencies}" libdesktop libdesktop_acquisition)
    FetchContent_Declare(libdesktop ${libdesktop_acquisition})
    FetchContent_MakeAvailable(libdesktop)
endif()

# libdos's own targets build without warnings: /W4 under MSVC, -Wall -Wextra
# under GCC.
function(libdos_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /MP $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# The emulator. Platform independent: no operating system headers and no file
# system.
add_library(libdos STATIC
    src/emu/bios.cpp
    src/emu/chips.cpp
    src/emu/command.cpp
    src/emu/cpu.cpp
    src/emu/debug.cpp
    src/emu/dos.cpp
    src/emu/machine.cpp
    src/emu/rom-font.cpp
    src/emu/shell.cpp
    src/emu/sound.cpp
    src/emu/vga.cpp
)

target_include_directories(libdos PUBLIC src/emu)

# Bootable DOS disk images - floppies and partitioned hard disks - and reading
# them back. Platform independent as well: a caller supplies the files' bytes
# and a sink or a source for the sectors.
add_library(libdos_disk STATIC src/disk/disk-image.cpp)
target_include_directories(libdos_disk PUBLIC src/disk)

# host_services over a folder: one directory presented to the emulated program
# as its whole drive. Shared by demu and dui. Standard C++ but for the calls in
# the operating system's own file.
add_library(libdos_host STATIC src/host/folder-host.cpp)
if(WIN32)
    target_sources(libdos_host PRIVATE src/host/host-win32.cpp)
else()
    target_sources(libdos_host PRIVATE src/host/host-posix.cpp)
endif()
target_include_directories(libdos_host PUBLIC src/host)
target_link_libraries(libdos_host PUBLIC libdos)

set(libdos_targets libdos libdos_disk libdos_host)
set(libdos_executables)

if(LIBDOS_BUILD_TOOLS)
    # ddc compiles C for 16-bit DOS in demu's own process: demu hands it the
    # source and what it includes, and gets the .COM or .EXE back.
    dd_dependency_arguments("${libdos_dependencies}" ddc ddc_acquisition)
    FetchContent_Declare(ddc ${ddc_acquisition})
    FetchContent_MakeAvailable(ddc)

    # demu: the command line runner, debugger and test suite. Runs a DOS
    # program headlessly, inspects, disassembles and traces one, and compiles
    # C for DOS. Deliberately uses no platform layer: its console is the
    # system's own terminal.
    add_executable(demu apps/demu/main.cpp apps/demu/runner.cpp apps/demu/boot.cpp apps/demu/lib-omf.c)
    if(WIN32)
        target_sources(demu PRIVATE apps/demu/terminal-win32.cpp)
    else()
        target_sources(demu PRIVATE apps/demu/terminal-posix.cpp)
    endif()
    target_link_libraries(demu PRIVATE libdos libdos_disk libdos_host ddc::core)

    # dimg: makes bootable floppy and hard disk images, lists what is on one
    # and copies files out.
    add_executable(dimg apps/dimg/main.cpp)
    target_link_libraries(dimg PRIVATE libdos_disk)

    list(APPEND libdos_targets demu dimg)
    list(APPEND libdos_executables demu dimg)
endif()

if(LIBDOS_BUILD_APP)
    # dui: a ui frame, drawn menu, picture texture, sound and key mapping, all
    # through libdesktop's four libraries.
    libdesktop_add_app(dui
        SOURCES     apps/dui/main.cpp
        ICON        apps/dui/res/dui.ico
        DESCRIPTION "dui - DOS emulator"
        OUTPUT_NAME dui
    )

    target_link_libraries(dui PRIVATE libdos libdos_host libdesktop::ui)
    list(APPEND libdos_targets dui)
    list(APPEND libdos_executables dui)
endif()

foreach(target ${libdos_targets})
    libdos_warnings(${target})
endforeach()

foreach(target ${libdos_executables})
    if(MSVC)
        target_link_options(${target} PRIVATE
            /DEBUG
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF>
        )
    endif()

    # exe/dui.exe and exe/demu-d.exe on Windows; exe/dui and exe/demu-d on
    # Linux.
    set_target_properties(${target} PROPERTIES
        DEBUG_POSTFIX -d
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/exe"
    )
endforeach()

if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
endif()
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(libdos_host_header_test src/host/host-header-test.cpp)
    libdos_warnings(libdos_host_header_test)
    add_test(NAME host_header_boundary COMMAND libdos_host_header_test)
    set_tests_properties(host_header_boundary PROPERTIES TIMEOUT 30 LABELS "libdos;headless")
    # The gates: demu's behavioural suite, dimg's round trip through image
    # files, then dui's offscreen self-check. A new check of src/ or of the
    # programs ddc compiles goes in the demu suite; there is no separate unit
    # test binary.
    if(LIBDOS_BUILD_TOOLS)
        add_test(NAME demu_suite COMMAND demu --test)
        set_tests_properties(demu_suite PROPERTIES
            TIMEOUT 120 LABELS "libdos;headless" WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
        add_test(NAME dimg_round_trip COMMAND "${CMAKE_COMMAND}" "-DDIMG=$<TARGET_FILE:dimg>"
            "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/dimg-test" -P "${PROJECT_SOURCE_DIR}/cmake/dimg-test.cmake")
        set_tests_properties(dimg_round_trip PROPERTIES TIMEOUT 60 LABELS "libdos;headless")
    endif()
    if(LIBDOS_BUILD_APP)
        add_test(NAME dui_selftest COMMAND dui -test)
        set_tests_properties(dui_selftest PROPERTIES
            TIMEOUT 120 LABELS "libdos;headless" WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
        # SDL's offscreen video and silent audio, so the self-check needs no
        # display or sound device.
        if(NOT WIN32)
            set_tests_properties(dui_selftest PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy")
        endif()
        # dui's agent session, driven as an agent drives it, out of sight.
        libdesktop_add_agent_test(dui LABELS "libdos;headless")
        find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME dui-mcp
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_mcp_session.py"
                        "${libdesktop_SOURCE_DIR}/tools" $<TARGET_FILE:dui>)
            set_tests_properties(dui-mcp PROPERTIES LABELS "libdos;headless" TIMEOUT 120)
            if(NOT WIN32)
                set_tests_properties(dui-mcp PROPERTIES
                    ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy")
            endif()
        endif()
    endif()
endif()
