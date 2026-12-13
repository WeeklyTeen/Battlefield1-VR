cmake_minimum_required(VERSION 3.20)
project(Battlefield1VR LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Fetch Khronos OpenXR SDK
include(FetchContent)
FetchContent_Declare(
    openxr_sdk
    GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
    GIT_TAG release-1.1.43
    GIT_SHALLOW TRUE
)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(openxr_sdk)

# Fetch MinHook
FetchContent_Declare(
    minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG master
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(minhook)

# Include directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# 1. Math Library
add_library(bf1vr_math INTERFACE)
target_include_directories(bf1vr_math INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(bf1vr_math INTERFACE
    openxr_loader
)

# Common Logging & Config Library
add_library(bf1vr_common STATIC
    src/module/Logger.hpp
    src/module/Logger.cpp
    src/module/VRConfig.hpp
    src/module/VRConfig.cpp
)
target_include_directories(bf1vr_common PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# 2. Render Library (D3D11)
add_library(bf1vr_render STATIC
    src/render/D3D11Device.hpp
    src/render/D3D11Device.cpp
    src/render/D3D11SceneRenderer.hpp
    src/render/D3D11SceneRenderer.cpp
)
target_link_libraries(bf1vr_render PUBLIC
    bf1vr_common
    bf1vr_math
    openxr_loader
    d3d11
    dxgi
    d3dcompiler
)

# 3. OpenXR Core & Input Library
add_library(bf1vr_xr STATIC
    src/xr/XrContext.hpp
    src/xr/XrContext.cpp
    src/xr/XrActions.hpp
    src/xr/XrActions.cpp
    src/input/VRInputMapper.hpp
    src/input/VRInputMapper.cpp
    src/input/VirtualXInputHook.hpp
    src/input/VirtualXInputHook.cpp
)
target_link_libraries(bf1vr_xr PUBLIC
    bf1vr_common
    bf1vr_render
    bf1vr_math
    openxr_loader
    minhook
)

# 4. Math, Input & Gameplay Logic Unit Tests
add_executable(test_math
    tests/test_math.cpp
)
target_link_libraries(test_math PRIVATE
    bf1vr_xr
    bf1vr_common
    bf1vr_math
)

# 5. Independent OpenXR Sandbox Application
add_executable(xr_sandbox
    apps/xr_sandbox/main.cpp
)
target_link_libraries(xr_sandbox PRIVATE
    bf1vr_xr
    bf1vr_render
    bf1vr_math
    openxr_loader
    d3d11
    dxgi
    d3dcompiler
)

# 6. BF1VR Dynamic Link Library (P05/P06 module)
add_library(bf1vr SHARED
    src/module/bf1vr_api.h
    src/module/bf1vr_dll.cpp
)
target_include_directories(bf1vr PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(bf1vr PRIVATE
    minhook
    d3d11
    dxgi
)

# 7. D3D11 Test Host Executable (P05 host)
add_executable(d3d11_host
    apps/d3d11_host/main.cpp
)
target_link_libraries(d3d11_host PRIVATE
    d3d11
    dxgi
    d3dcompiler
)

# 8. DXGI Proxy DLL (Sideloading entry for BF1 / D3D11)
add_library(dxgi_proxy SHARED
    src/proxy/dxgi_proxy.cpp
    src/proxy/dxgi.def
    src/render/VRGamePresenter.hpp
    src/render/VRGamePresenter.cpp
    src/render/VRHudOverlay.hpp
    src/render/VRHudOverlay.cpp
    src/render/D3D11PipelineProbe.hpp
    src/render/D3D11PipelineProbe.cpp
    src/render/PngSaver.hpp
    src/render/PngSaver.cpp
    src/telemetry/VRTelemetryServer.hpp
    src/telemetry/VRTelemetryServer.cpp
    src/bf1/FrostbiteRenderView.hpp
    src/bf1/FrostbiteGameRendererHook.hpp
    src/bf1/FrostbiteGameRendererHook.cpp
    src/bf1/FrostbiteTypeProbe.hpp
    src/bf1/FrostbiteTypeProbe.cpp
    src/bf1/FrostbiteWeaponBridge.hpp
    src/bf1/FrostbiteWeaponBridge.cpp
    src/sigscan/SigScan.h
    src/sigscan/SigScan.cpp
)
set_target_properties(dxgi_proxy PROPERTIES
    OUTPUT_NAME "dxgi"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/proxy"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/proxy"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/proxy"
)
target_link_libraries(dxgi_proxy PRIVATE
    bf1vr_common
    bf1vr_xr
    bf1vr_render
    bf1vr_math
    openxr_loader
    minhook
    d3d11
    dxgi
    d3dcompiler
    imm32
)

# Testing
enable_testing()
add_test(NAME MathTest COMMAND test_math)
add_test(NAME D3D11HostLifecycleTest COMMAND d3d11_host --auto-test --dll $<TARGET_FILE:bf1vr>)
