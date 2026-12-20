cmake_minimum_required(VERSION 3.24)

# The emulator, its disk images, the folder host, the shared base, the tools - demu, dimg and dui - and their tests are
# C17 (dd's docs/c.md); the public headers are checked as C++ too.
project(libdos LANGUAGES C CXX VERSION 2.0.0)

option(DD_SANITIZE "Build with AddressSanitizer (and UBSan on GCC)" OFF)

# Windows through MSVC, Linux through GCC, macOS through Clang.
if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "On Windows libdos builds with MSVC.")
elseif(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "libdos builds on Windows, Linux, and macOS.")
endif()

# The folder host reaches the system through libdesktop's sys layer, so building it fetches libdesktop. A project that
# embeds libdos gets the libraries; the tools are built when libdos is the top-level project: demu and dimg, C on the
# libraries and sys with ddc embedded in demu, and dui, C on libdesktop's platform and views ui.
option(LIBDOS_FOLDER_HOST "Build libdos_folder_host, dos_host over a folder (fetches libdesktop for its sys layer)" ON)
option(LIBDOS_APPS "Build demu and dimg, the command-line tools (needs the folder host; fetches ddc for demu)"
    ${PROJECT_IS_TOP_LEVEL})
option(LIBDOS_DUI "Build dui, the windowed app, on libdesktop's platform and views ui (needs the folder host)"
    ${PROJECT_IS_TOP_LEVEL})

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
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

if(DD_SANITIZE)
    if(MSVC)
        foreach(lang IN ITEMS C CXX)
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${lang}_FLAGS_DEBUG "${CMAKE_${lang}_FLAGS_DEBUG}")
        endforeach()
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

# dd's C settings and warnings, as errors, for every first-party C target: dd_c_target(<target>).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake")

if(PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD)
    include(CTest)
endif()
set(libdos_testing OFF)
if((PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD) AND BUILD_TESTING)
    set(libdos_testing ON)
endif()

if((LIBDOS_APPS OR LIBDOS_DUI) AND NOT LIBDOS_FOLDER_HOST)
    message(FATAL_ERROR "LIBDOS_APPS and LIBDOS_DUI need LIBDOS_FOLDER_HOST.")
endif()

# cmake/dd-dependencies.json pins libdesktop and ddc. A sibling checkout beside this one - ../libdesktop, ../ddc - is
# built instead of the pin when there is one, so a green local build says nothing about the pin.
option(DD_SIBLINGS
    "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
set(libdos_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")
if(LIBDOS_FOLDER_HOST OR LIBDOS_APPS OR LIBDOS_DUI)
    dd_dependency_arguments("${libdos_dependencies}" libdesktop libdesktop_acquisition)
    FetchContent_Declare(libdesktop ${libdesktop_acquisition})
    FetchContent_MakeAvailable(libdesktop)
    if(NOT TARGET libdesktop::sys)
        message(FATAL_ERROR "The selected libdesktop lacks libdesktop::sys. Use a sibling checkout with the C sys "
            "layer (DD_SIBLINGS=ON), or configure with LIBDOS_FOLDER_HOST, LIBDOS_APPS and LIBDOS_DUI all OFF.")
    endif()
endif()
# ddc compiles the tests' DOS programs at build time, and is embedded in demu.
if(libdos_testing OR LIBDOS_APPS)
    dd_dependency_arguments("${libdos_dependencies}" ddc ddc_acquisition)
    FetchContent_Declare(ddc ${ddc_acquisition})
    FetchContent_MakeAvailable(ddc)
endif()

# ---- The libraries --------------------------------------------------------------------------------------------------

# The base every libdos library compiles against: the trap behind DOS_CHECK, and the checked accessors over dd.h's
# types in src/base/dos-base.h, which is internal. include/ - dd.h and libdos/*.h - is every library's public path.
add_library(libdos_base STATIC src/base/dos-base.c)
add_library(libdos::base ALIAS libdos_base)
target_include_directories(libdos_base
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/base")
dd_c_target(libdos_base)

# The emulator: libdos/machine.h, host.h and debug.h. No operating system header and no system call: what it needs of
# the system comes through the host tables, and its memory from the caller.
add_library(libdos STATIC
    src/emu/bios.c
    src/emu/chips.c
    src/emu/command.c
    src/emu/cpu.c
    src/emu/debug.c
    src/emu/dos.c
    src/emu/host.c
    src/emu/machine.c
    src/emu/rom-font.c
    src/emu/shell.c
    src/emu/sound.c
    src/emu/vga.c
)
add_library(libdos::libdos ALIAS libdos)
target_include_directories(libdos PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/base" "${CMAKE_CURRENT_SOURCE_DIR}/src/emu")
target_link_libraries(libdos PUBLIC libdos_base)
# The OPL's waveforms and the VGA's 256-colour palette use <math.h>, which Linux keeps in libm.
if(NOT WIN32)
    target_link_libraries(libdos PRIVATE m)
endif()
dd_c_target(libdos)

# Bootable DOS disk images - floppies and partitioned hard disks - and reading them back: libdos/disk-image.h. A caller
# supplies the files' bytes and dd.h's file reader or writer for the image.
add_library(libdos_disk STATIC src/disk/disk-image.c)
add_library(libdos::disk ALIAS libdos_disk)
target_include_directories(libdos_disk PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/base")
target_link_libraries(libdos_disk PUBLIC libdos_base)
dd_c_target(libdos_disk)

# dos_host over a folder: one directory presented to the emulated program as its whole drive, libdos/folder-host.h.
# The only target that reaches the system, through libdesktop's sys layer; its header names nothing of sys's.
if(LIBDOS_FOLDER_HOST)
    add_library(libdos_folder_host STATIC src/host/folder-host.c)
    add_library(libdos::folder_host ALIAS libdos_folder_host)
    target_include_directories(libdos_folder_host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/base")
    target_link_libraries(libdos_folder_host PUBLIC libdos_base PRIVATE libdesktop::sys)
    dd_c_target(libdos_folder_host)
endif()

# ---- The applications -----------------------------------------------------------------------------------------------

if(PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD)
    add_executable(libdos_embed_example examples/embedding/main.c)
    target_link_libraries(libdos_embed_example PRIVATE libdos::libdos)
    dd_c_target(libdos_embed_example)
    if(BUILD_TESTING)
        add_test(NAME libdos-embed-example COMMAND "${CMAKE_COMMAND}" "-DEXAMPLE=$<TARGET_FILE:libdos_embed_example>"
            -P "${PROJECT_SOURCE_DIR}/cmake/embed-example-test.cmake")
        set_tests_properties(libdos-embed-example PROPERTIES LABELS "libdos;headless" TIMEOUT 10)
    endif()
endif()

# The applications' C files that may call the C runtime's allocator, each with its reason, for alloc-sites below (dd's
# docs/build.md, "The checks"). demu and dimg have none: they give every library sys's heap, sys_heap_allocator(). dui's
# apps/dui/heap.c is its allocator, the C runtime's malloc and free, counted for an agent's diagnostics: the one file of
# dui's that calls them (dd's docs/memory.md, "The allocator"). alloc-sites reads apps/ whether or not the
# applications are built, so the list does not depend on LIBDOS_DUI.
set(libdos_alloc_allowed apps/dui/heap.c)

# Where the applications land: exe/demu.exe and exe/demu-d.exe on Windows, exe/demu and exe/demu-d elsewhere, under
# the build tree for a sanitized build. A release build is linked with its unused code and data folded away.
function(libdos_executable target)
    if(MSVC)
        target_link_options(${target} PRIVATE
            /DEBUG
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF>
        )
    endif()
    if(DD_SANITIZE)
        set(output_dir "${CMAKE_BINARY_DIR}/exe")
    else()
        set(output_dir "${PROJECT_SOURCE_DIR}/exe")
    endif()
    set_target_properties(${target} PROPERTIES
        DEBUG_POSTFIX -d
        RUNTIME_OUTPUT_DIRECTORY "${output_dir}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${output_dir}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${output_dir}"
    )
endfunction()

if(LIBDOS_APPS)
    # demu: the program runner, the debugger and a C compiler for DOS. Runs a DOS program headlessly, inspects,
    # disassembles and traces one, boots disk images, and compiles C with ddc, which it embeds; its console is the
    # system's own terminal. Its memory is sys's heap. Fenced: terminal_win.c or terminal_posix.c, the system's
    # terminal, and cc_ddc.c calls into ddc's allocator-based DOS compiler API.
    add_executable(demu
        apps/demu/main.c
        apps/demu/boot.c
        apps/demu/cc.c
        apps/demu/cc_ddc.c
        apps/demu/lib-omf.c
        apps/demu/runner.c
    )
    if(WIN32)
        target_sources(demu PRIVATE apps/demu/terminal_win.c)
    else()
        target_sources(demu PRIVATE apps/demu/terminal_posix.c)
    endif()
    target_link_libraries(demu PRIVATE libdos::libdos libdos::folder_host libdesktop::sys ddc::core)
    dd_c_target(demu)
    libdos_executable(demu)

    # dimg: makes bootable floppy and hard disk images, lists what is on one and copies files out. Fenced:
    # sparse_win.c or sparse_posix.c, which keep a hard disk image sparse.
    add_executable(dimg apps/dimg/main.c)
    if(WIN32)
        target_sources(dimg PRIVATE apps/dimg/sparse_win.c)
    else()
        target_sources(dimg PRIVATE apps/dimg/sparse_posix.c)
    endif()
    target_link_libraries(dimg PRIVATE libdos::disk libdesktop::sys)
    dd_c_target(dimg)
    libdos_executable(dimg)

    if(libdos_testing)
        # demu's command line as a script drives it: --cc and what it writes, its map and its refusals, the runner's
        # console, tail, environment, exit code and LIB, the debugger's commands, and boot mode against a boot sector
        # of the test's own.
        add_test(NAME demu-cli COMMAND "${CMAKE_COMMAND}" "-DDEMU=$<TARGET_FILE:demu>"
            "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/demu-test" "-DSOURCE=${PROJECT_SOURCE_DIR}"
            -P "${PROJECT_SOURCE_DIR}/cmake/demu-test.cmake")
        set_tests_properties(demu-cli PROPERTIES TIMEOUT 300 LABELS "libdos;headless")
        # dimg's round trip through image files, as its command line makes and reads them.
        add_test(NAME dimg_round_trip COMMAND "${CMAKE_COMMAND}" "-DDIMG=$<TARGET_FILE:dimg>"
            "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/dimg-test" -P "${PROJECT_SOURCE_DIR}/cmake/dimg-test.cmake")
        set_tests_properties(dimg_round_trip PROPERTIES TIMEOUT 60 LABELS "libdos;headless")
    endif()
endif()

if(LIBDOS_DUI)
    # dui, the windowed app: its target, resources and tests.
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dui.cmake")
endif()

# ---- The tests ------------------------------------------------------------------------------------------------------

if(libdos_testing)
    # The DOS programs the tests run, built by ddc from tests/dos, dos/lib and examples/xtree into one folder, which each
    # test executable is given as --data. A program a test runs for each processor is built for each.
    set(libdos_programs "${CMAKE_CURRENT_BINARY_DIR}/dos-programs")
    set(libdos_program_files)
    function(libdos_dos_program output)
        cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;OPTIONS;DEPENDS")
        add_custom_command(OUTPUT "${libdos_programs}/${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${libdos_programs}"
            COMMAND ddc --target=dos ${arg_OPTIONS} -o "${libdos_programs}/${output}" ${arg_SOURCES}
            DEPENDS ddc ${arg_SOURCES} ${arg_DEPENDS}
            COMMENT "ddc ${output}"
            VERBATIM)
        set(libdos_program_files ${libdos_program_files} "${libdos_programs}/${output}" PARENT_SCOPE)
    endfunction()
    set(libdos_dos "${CMAKE_CURRENT_SOURCE_DIR}/tests/dos")
    # The C library and the headers DOS programs compile against.
    set(libdos_lib "${CMAKE_CURRENT_SOURCE_DIR}/dos/lib")
    set(libdos_include "${CMAKE_CURRENT_SOURCE_DIR}/dos/include")
    file(GLOB_RECURSE libdos_headers CONFIGURE_DEPENDS "${libdos_include}/*.h")
    foreach(cpu IN ITEMS 8086 386)
        foreach(name IN ITEMS arithmetic wide placement indirect variadic child parent constants copies exits files)
            libdos_dos_program(${name}-${cpu}.com SOURCES "${libdos_dos}/${name}.c" OPTIONS --cpu=${cpu} --format=com)
        endforeach()
        foreach(level IN ITEMS 0 2 3)
            libdos_dos_program(calls-O${level}-${cpu}.com SOURCES "${libdos_dos}/calls.c"
                OPTIONS --cpu=${cpu} --format=com -O${level})
        endforeach()
        libdos_dos_program(small-${cpu}.exe SOURCES "${libdos_dos}/small.c" OPTIONS --cpu=${cpu} --format=exe)
        # clib.c with libc.c as a source of its own, and with libc.c included into it.
        libdos_dos_program(clib-${cpu}.com SOURCES "${libdos_dos}/clib.c" "${libdos_lib}/libc.c"
            OPTIONS --cpu=${cpu} --format=com -I "${libdos_include}" DEPENDS ${libdos_headers})
        libdos_dos_program(clib1-${cpu}.com SOURCES "${libdos_dos}/clib.c"
            OPTIONS --cpu=${cpu} --format=com -DONE_SOURCE -I "${libdos_include}" -I "${libdos_lib}"
            DEPENDS "${libdos_lib}/libc.c" ${libdos_headers})
    endforeach()
    foreach(name IN ITEMS handles kid command command2 screen waits envparent drain walk probe disk di)
        libdos_dos_program(${name}-8086.com SOURCES "${libdos_dos}/${name}.c" OPTIONS --cpu=8086 --format=com)
    endforeach()
    set(libdos_xtree "${CMAKE_CURRENT_SOURCE_DIR}/examples/xtree")
    libdos_dos_program(xtree.exe
        SOURCES "${libdos_xtree}/xtree.c" "${libdos_xtree}/dosio.c" "${libdos_xtree}/tree.c" "${libdos_xtree}/screen.c"
                "${libdos_xtree}/ops.c"
        OPTIONS --cpu=8086 --format=exe --stack=3072 -I "${libdos_xtree}")
    add_custom_target(libdos_dos_programs ALL DEPENDS ${libdos_program_files})

    # The libraries' suites, which reach into the machine through the emulator's own headers. A suite is a test of its
    # own, so ctest runs them in parallel.
    add_executable(libdos_tests
        tests/libdos_tests_main.c
        tests/base_tests.c
        tests/boot_tests.c
        tests/cpu_tests.c
        tests/debug_tests.c
        tests/disk_tests.c
        tests/dos_tests.c
        tests/host_tests.c
        tests/instance_tests.c
        tests/program_tests.c
        tests/shell_tests.c
        tests/video_tests.c
        tests/fake_host.c
        tests/sectors.c
        tests/support.c
    )
    target_include_directories(libdos_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/src/base" "${CMAKE_CURRENT_SOURCE_DIR}/src/emu")
    target_link_libraries(libdos_tests PRIVATE libdos::libdos libdos::disk)
    dd_c_target(libdos_tests)
    add_dependencies(libdos_tests libdos_dos_programs)
    foreach(suite IN ITEMS base cpu video dos shell programs debug boot disk instance host)
        add_test(NAME libdos-${suite} COMMAND libdos_tests --data "${libdos_programs}" "${suite}.*")
        set_tests_properties(libdos-${suite} PROPERTIES LABELS "libdos;headless" TIMEOUT 300)
    endforeach()

    # The folder host's suites, on folders of their own under the system's temporary folder. host_header_tests.c is
    # fenced: its #if names the systems' header guards, which is the boundary it checks.
    if(LIBDOS_FOLDER_HOST)
        add_executable(libdos_folder_host_tests
            tests/folder_tests_main.c
            tests/folder_host_tests.c
            tests/host_header_tests.c
            tests/xtree_tests.c
            tests/scratch.c
            tests/support.c
        )
        target_include_directories(libdos_folder_host_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_SOURCE_DIR}/src/base"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/emu")
        target_link_libraries(libdos_folder_host_tests PRIVATE libdos::folder_host libdos::libdos libdesktop::sys)
        dd_c_target(libdos_folder_host_tests)
        add_dependencies(libdos_folder_host_tests libdos_dos_programs)
        foreach(suite IN ITEMS header folder xtree)
            add_test(NAME libdos-${suite} COMMAND libdos_folder_host_tests --data "${libdos_programs}" "${suite}.*")
            set_tests_properties(libdos-${suite} PROPERTIES LABELS "libdos;headless" TIMEOUT 300)
        endforeach()
    endif()

    # Each public header compiled alone, as C and as C++, in a translation unit of its own, so that none leans on what
    # another included before it.
    file(GLOB libdos_public_headers RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/include" CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdos/*.h")
    list(APPEND libdos_public_headers dd.h)
    set(libdos_header_checks)
    foreach(header IN LISTS libdos_public_headers)
        string(MAKE_C_IDENTIFIER "${header}" header_check)
        foreach(ext IN ITEMS c cpp)
            set(check "${CMAKE_CURRENT_BINARY_DIR}/header_checks/${header_check}.${ext}")
            file(CONFIGURE OUTPUT "${check}" CONTENT "#include \"${header}\"\n")
            list(APPEND libdos_header_checks "${check}")
        endforeach()
    endforeach()
    add_library(libdos_header_checks OBJECT ${libdos_header_checks})
    target_include_directories(libdos_header_checks PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    dd_c_target(libdos_header_checks)
    # The build compiles them; the test compiles any that changed since.
    add_test(NAME libdos-headers COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --config $<CONFIG>
        --target libdos_header_checks)
    set_tests_properties(libdos-headers PROPERTIES LABELS "libdos;headless" TIMEOUT 600)

    # This repository's copies of dd.h and dd_test.h are the dd checkout's (dd's docs/dd-h.md).
    add_test(NAME dd-h COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}" -P "${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake")
    set_tests_properties(dd-h PROPERTIES LABELS "libdos;headless" TIMEOUT 30)

    # No C source calls the C runtime's allocator (dd's docs/build.md, "The checks"): a library's memory comes from its
    # caller, and an application's from sys's heap or the one file of its own listed in libdos_alloc_allowed - dui's
    # alone.
    add_test(NAME alloc-sites COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}" "-DDIRS=src;include;apps"
        "-DALLOWED=${libdos_alloc_allowed}" -P "${PROJECT_SOURCE_DIR}/cmake/alloc-sites.cmake")
    set_tests_properties(alloc-sites PROPERTIES LABELS "libdos;headless" TIMEOUT 30
        PASS_REGULAR_EXPRESSION "alloc-sites: [1-9][0-9]* C files checked, none allocates outside the base")
endif()
