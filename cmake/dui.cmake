# libdos by Zac Walker
#
# dui, the windowed app: C17 on libdesktop's views ui (apps/dui), its resources and its tests. CMakeLists.txt includes
# this file inside if(LIBDOS_DUI), after the libraries, demu and dimg, so libdos_executable(), libdos_testing and
# libdesktop's targets are all there. Its allocator, apps/dui/heap.c, is in CMakeLists.txt's libdos_alloc_allowed.

# dui_core: all of dui but its entry - its state, window, views, commands and menus, the machine it runs, the agent's
# tools, the keys and its allocator - which the app links, and the tests drive as the app does.
add_library(dui_core STATIC
    apps/dui/agent.c
    apps/dui/app.c
    apps/dui/dui.h
    apps/dui/heap.c
    apps/dui/keys.c
)
target_include_directories(dui_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/apps/dui")
target_link_libraries(dui_core PUBLIC
    libdos::libdos libdos::folder_host libdesktop::platform libdesktop::ui libdesktop::sys)
dd_c_target(dui_core)

# dui: its entry, with the icon, manifest and version information on Windows, its bundle on macOS, and its artwork
# (res/app-icon.bmp) embedded for the window's icon elsewhere.
libdesktop_add_app(dui
    SOURCES     apps/dui/main.c
    ICON        apps/dui/res/dui.ico
    DESCRIPTION "dui - DOS emulator"
    OUTPUT_NAME dui
)
target_link_libraries(dui PRIVATE dui_core)
dd_c_target(dui)
libdos_executable(dui)

if(libdos_testing)
    # The windows are out of sight on every system: cloaked on Windows, SDL's offscreen driver on Linux and its dummy
    # one on macOS, with SDL's silent audio, so the tests need no one at the keyboard and no sound device.
    set(dui_test_environment "")
    if(APPLE)
        set(dui_test_environment "SDL_VIDEODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
    elseif(NOT WIN32)
        set(dui_test_environment "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy")
    endif()

    # dui's suite: the layout, the keys and the agent's queue as functions, and the app run headless through the
    # platform's loop on folders of its own under the system's temporary folder.
    add_executable(dui_tests
        tests/dui_tests_main.c
        tests/dui_tests.c
        tests/scratch.c
    )
    target_include_directories(dui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(dui_tests PRIVATE dui_core libdesktop::sys)
    dd_c_target(dui_tests)
    add_test(NAME libdos-dui COMMAND dui_tests "dui.*")
    set_tests_properties(libdos-dui PROPERTIES LABELS "libdos;headless" TIMEOUT 300)

    # The shipped program's own check: -test runs it out of sight, looks at its picture after 120 frames, and exits 0.
    add_test(NAME dui_selftest COMMAND dui -test)
    set_tests_properties(dui_selftest PROPERTIES
        TIMEOUT 120 LABELS "libdos;headless" WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")

    # dui's agent session, driven as an agent drives it, out of sight: libdesktop's smoke test of every application's
    # session, and dui's own tools through libdesktop's MCP client.
    libdesktop_add_agent_test(dui LABELS "libdos;headless")
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME dui-mcp
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/test_mcp_session.py"
                    "${libdesktop_SOURCE_DIR}/tools" $<TARGET_FILE:dui>)
        set_tests_properties(dui-mcp PROPERTIES LABELS "libdos;headless" TIMEOUT 120)
    endif()

    if(dui_test_environment)
        set_tests_properties(libdos-dui dui_selftest PROPERTIES ENVIRONMENT "${dui_test_environment}")
        if(TEST dui-mcp)
            set_tests_properties(dui-mcp PROPERTIES ENVIRONMENT "${dui_test_environment}")
        endif()
    endif()
endif()