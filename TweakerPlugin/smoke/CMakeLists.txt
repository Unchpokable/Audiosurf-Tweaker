# Visual smoke harness for the real TweakerPlugin overlay UI (Win32 + OpenGL3) - see main.cxx.
# Run without arguments it is an interactive window; with --shots/--compare it is the snapshot stand
# (shots.hxx, Docs/Internal/tweaker-plugin-widgets.md, "Снимочный стенд").
# Not part of the default ALL build — request explicitly:
#   cmake --build --preset x86-release --target smoke_test
# or:
#   cmake --build --preset smoke

set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/ImGui")

add_executable(smoke_test EXCLUDE_FROM_ALL
    main.cxx
    fake_host.cxx
    gl_backdrop.cxx
    gl_texture.cxx
    shots.cxx
    scenes.cxx
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp"
)

target_include_directories(smoke_test PRIVATE
    "${IMGUI_DIR}/backends"
)

# libminiz for the PNG encoder (shots.cxx); shell32 for CommandLineToArgvW (main.cxx).
target_link_libraries(smoke_test PRIVATE
    tweaker_ui
    tweaker_resource
    libstb
    libminiz
    opengl32
    gdi32
    shell32
)

# Embed the same packed assets as the DLL so resource::initialize can be tested.
if(TWEAKER_ASSETS_RC)
    target_sources(smoke_test PRIVATE "${TWEAKER_ASSETS_RC}")

    # That .rc references compiled shader bytecode by path (see src/resource/CMakeLists.txt), so rc
    # cannot run before fxc has. smoke_test never binds those shaders - it has no D3D9 device - but
    # it does have to link the resources they live in.
    if(TARGET tweaker_shaders)
        add_dependencies(smoke_test tweaker_shaders)
    endif()
endif()

set_target_properties(smoke_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    OUTPUT_NAME "tweaker_ui_smoke"
)

if(MSVC)
    target_compile_options(smoke_test PRIVATE /W3)
    # Backends are third-party; skip TweakerPlugin PCH if inherited somehow.
    set_source_files_properties(
        "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp"
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON
    )
endif()
