#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <iostream>
#include <string>
#include <vector>

#include "../../src/module/bf1vr_api.h"

using Microsoft::WRL::ComPtr;
using namespace DirectX;

typedef bool (*PFN_BF1VR_InitializeForHost)(const BF1VRHostContext* context);
typedef void (*PFN_BF1VR_OnResize)(uint32_t width, uint32_t height);
typedef void (*PFN_BF1VR_Shutdown)();
typedef const char* (*PFN_BF1VR_GetVersion)();

static const char* g_hostShaderHLSL = R"(
cbuffer HostConstantBuffer : register(b0)
{
    matrix ModelViewProjection;
};

struct VS_INPUT
{
    float3 pos : POSITION;
    float4 col : COLOR;
};

struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float4 col : COLOR;
};

PS_INPUT VSMain(VS_INPUT input)
{
    PS_INPUT output;
    output.pos = mul(float4(input.pos, 1.0f), ModelViewProjection);
    output.col = input.col;
    return output;
}

float4 PSMain(PS_INPUT input) : SV_TARGET
{
    return input.col;
}
)";

struct HostVertex {
    XMFLOAT3 pos;
    XMFLOAT4 col;
};

class D3D11HostApp {
public:
    D3D11HostApp() = default;
    ~D3D11HostApp() { Cleanup(); }

    bool Initialize(HINSTANCE hInstance, int width, int height, const std::wstring& dllPath);
    void Run(int frameLimit = 0);
    void Cleanup();

private:
    static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void Resize(UINT width, UINT height);
    void Render(float angle);

    HWND m_hWnd = nullptr;
    UINT m_width = 800;
    UINT m_height = 600;

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<IDXGISwapChain> m_swapChain;
    ComPtr<ID3D11RenderTargetView> m_rtv;
    ComPtr<ID3D11DepthStencilView> m_dsv;
    ComPtr<ID3D11Texture2D> m_depthBuffer;

    ComPtr<ID3D11VertexShader> m_vs;
    ComPtr<ID3D11PixelShader> m_ps;
    ComPtr<ID3D11InputLayout> m_layout;
    ComPtr<ID3D11Buffer> m_cb;
    ComPtr<ID3D11Buffer> m_vb;
    ComPtr<ID3D11Buffer> m_ib;
    UINT m_indexCount = 0;

    // DLL 动态加载状态
    HMODULE m_hDll = nullptr;
    PFN_BF1VR_InitializeForHost m_pfnInit = nullptr;
    PFN_BF1VR_OnResize m_pfnResize = nullptr;
    PFN_BF1VR_Shutdown m_pfnShutdown = nullptr;
    PFN_BF1VR_GetVersion m_pfnGetVersion = nullptr;
    bool m_dllInitialized = false;
};

LRESULT CALLBACK D3D11HostApp::WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    D3D11HostApp* app = reinterpret_cast<D3D11HostApp*>(GetWindowLongPtr(hWnd, GWLP_USERDATA));
    switch (msg) {
    case WM_SIZE:
        if (app && wParam != SIZE_MINIMIZED) {
            UINT w = LOWORD(lParam);
            UINT h = HIWORD(lParam);
            app->Resize(w, h);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hWnd, msg, wParam, lParam);
}

void D3D11HostApp::Resize(UINT width, UINT height) {
    if (width == 0 || height == 0) return;
    m_width = width;
    m_height = height;

    if (!m_swapChain) return;

    // 释放所有依赖 backbuffer 的引用
    m_rtv.Reset();
    m_dsv.Reset();
    m_depthBuffer.Reset();

    HRESULT hr = m_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        std::cerr << "[Host] ResizeBuffers failed. HR: " << std::hex << hr << std::dec << std::endl;
        return;
    }

    ComPtr<ID3D11Texture2D> backBuffer;
    m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    m_device->CreateRenderTargetView(backBuffer.Get(), nullptr, &m_rtv);

    D3D11_TEXTURE2D_DESC dd{};
    dd.Width = width;
    dd.Height = height;
    dd.MipLevels = 1;
    dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    m_device->CreateTexture2D(&dd, nullptr, &m_depthBuffer);
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), nullptr, &m_dsv);

    std::cout << "[Host] SwapChain resized to " << width << "x" << height << std::endl;

    // 通知 DLL 模块
    if (m_pfnResize && m_dllInitialized) {
        m_pfnResize(width, height);
    }
}

bool D3D11HostApp::Initialize(HINSTANCE hInstance, int width, int height, const std::wstring& dllPath) {
    m_width = width;
    m_height = height;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"BF1VR_D3D11HostWindow";
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    m_hWnd = CreateWindowExW(
        0, wc.lpszClassName, L"BF1VR D3D11 Test Host (P05)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!m_hWnd) {
        std::cerr << "[Host] Failed to create Win32 window." << std::endl;
        return false;
    }

    SetWindowLongPtr(m_hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(m_hWnd, SW_SHOW);
    UpdateWindow(m_hWnd);

    // 创建 D3D11 设备与交换链
    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferCount = 2;
    scd.BufferDesc.Width = width;
    scd.BufferDesc.Height = height;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.BufferDesc.RefreshRate.Numerator = 60;
    scd.BufferDesc.RefreshRate.Denominator = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.OutputWindow = m_hWnd;
    scd.SampleDesc.Count = 1;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT flags = 0;
#if defined(_DEBUG)
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    D3D_FEATURE_LEVEL featureLevels[] = { D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL obtainedLevel;

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        featureLevels, 1, D3D11_SDK_VERSION, &scd,
        &m_swapChain, &m_device, &obtainedLevel, &m_context
    );

    if (FAILED(hr)) {
        std::cerr << "[Host] D3D11CreateDeviceAndSwapChain failed. HR: " << std::hex << hr << std::dec << std::endl;
        return false;
    }

    Resize(width, height);

    // 编译着色器
    ComPtr<ID3DBlob> vsBlob, psBlob;
    D3DCompile(g_hostShaderHLSL, strlen(g_hostShaderHLSL), nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsBlob, nullptr);
    D3DCompile(g_hostShaderHLSL, strlen(g_hostShaderHLSL), nullptr, nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psBlob, nullptr);
    m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
    m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);

    D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(HostVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(HostVertex, col), D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    m_device->CreateInputLayout(layoutDesc, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout);

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(XMMATRIX);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    m_device->CreateBuffer(&cbd, nullptr, &m_cb);

    // 创建旋转立方体顶点与索引
    HostVertex vertices[] = {
        { XMFLOAT3(-1.0f, -1.0f, -1.0f), XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f) },
        { XMFLOAT3( 1.0f, -1.0f, -1.0f), XMFLOAT4(1.0f, 0.0f, 0.0f, 1.0f) },
        { XMFLOAT3( 1.0f,  1.0f, -1.0f), XMFLOAT4(1.0f, 1.0f, 0.0f, 1.0f) },
        { XMFLOAT3(-1.0f,  1.0f, -1.0f), XMFLOAT4(0.0f, 1.0f, 0.0f, 1.0f) },
        { XMFLOAT3(-1.0f, -1.0f,  1.0f), XMFLOAT4(0.0f, 0.0f, 1.0f, 1.0f) },
        { XMFLOAT3( 1.0f, -1.0f,  1.0f), XMFLOAT4(1.0f, 0.0f, 1.0f, 1.0f) },
        { XMFLOAT3( 1.0f,  1.0f,  1.0f), XMFLOAT4(1.0f, 1.0f, 1.0f, 1.0f) },
        { XMFLOAT3(-1.0f,  1.0f,  1.0f), XMFLOAT4(0.0f, 1.0f, 1.0f, 1.0f) }
    };

    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = sizeof(vertices);
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vData{ vertices };
    m_device->CreateBuffer(&vbd, &vData, &m_vb);

    WORD indices[] = {
        0,2,1, 0,3,2,
        1,2,6, 1,6,5,
        4,5,7, 5,6,7,
        0,7,3, 0,4,7,
        0,1,5, 0,5,4,
        3,6,2, 3,7,6
    };
    m_indexCount = ARRAYSIZE(indices);

    D3D11_BUFFER_DESC ibd{};
    ibd.ByteWidth = sizeof(indices);
    ibd.Usage = D3D11_USAGE_IMMUTABLE;
    ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA iData{ indices };
    m_device->CreateBuffer(&ibd, &iData, &m_ib);

    std::cout << "[Host] D3D11 Host initialized successfully. HWND: " << m_hWnd << std::endl;

    // 动态加载 bf1vr.dll 并验证生命周期
    if (!dllPath.empty()) {
        std::wcout << L"[Host] Loading target DLL: " << dllPath << std::endl;
        m_hDll = LoadLibraryW(dllPath.c_str());
        if (!m_hDll) {
            DWORD err = GetLastError();
            std::cerr << "[Host ERROR] LoadLibraryW failed with Windows error: " << err << std::endl;
            return false;
        }

        std::cout << "[Host] DLL loaded successfully into process memory (HMODULE: " << m_hDll << ")." << std::endl;

        m_pfnInit = (PFN_BF1VR_InitializeForHost)GetProcAddress(m_hDll, "BF1VR_InitializeForHost");
        m_pfnResize = (PFN_BF1VR_OnResize)GetProcAddress(m_hDll, "BF1VR_OnResize");
        m_pfnShutdown = (PFN_BF1VR_Shutdown)GetProcAddress(m_hDll, "BF1VR_Shutdown");
        m_pfnGetVersion = (PFN_BF1VR_GetVersion)GetProcAddress(m_hDll, "BF1VR_GetVersion");

        if (!m_pfnInit || !m_pfnShutdown || !m_pfnGetVersion) {
            std::cerr << "[Host ERROR] Required DLL export functions not found." << std::endl;
            return false;
        }

        std::cout << "[Host] DLL version string: " << m_pfnGetVersion() << std::endl;

        BF1VRHostContext ctx{};
        ctx.hWnd = m_hWnd;
        ctx.d3d11Device = m_device.Get();
        ctx.d3d11Context = m_context.Get();
        ctx.swapChain = m_swapChain.Get();
        ctx.width = m_width;
        ctx.height = m_height;

        bool ok = m_pfnInit(&ctx);
        if (ok) {
            m_dllInitialized = true;
            std::cout << "[Host] DLL BF1VR_InitializeForHost succeeded (Module is Active)." << std::endl;
        } else {
            std::cerr << "[Host] DLL initialization returned false." << std::endl;
            return false;
        }
    }

    return true;
}

void D3D11HostApp::Render(float angle) {
    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(m_width);
    vp.Height = static_cast<float>(m_height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    m_context->RSSetViewports(1, &vp);

    m_context->OMSetRenderTargets(1, m_rtv.GetAddressOf(), m_dsv.Get());

    const float clearCol[4] = { 0.1f, 0.1f, 0.15f, 1.0f };
    m_context->ClearRenderTargetView(m_rtv.Get(), clearCol);
    m_context->ClearDepthStencilView(m_dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

    XMMATRIX world = XMMatrixRotationY(angle) * XMMatrixRotationX(angle * 0.5f);
    XMVECTOR eye = XMVectorSet(0.0f, 2.5f, -4.0f, 0.0f);
    XMVECTOR at = XMVectorSet(0.0f, 0.0f, 0.0f, 0.0f);
    XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    XMMATRIX view = XMMatrixLookAtLH(eye, at, up);
    XMMATRIX proj = XMMatrixPerspectiveFovLH(XM_PIDIV4, static_cast<float>(m_width) / m_height, 0.1f, 100.0f);

    XMMATRIX mvp = world * view * proj;

    D3D11_MAPPED_SUBRESOURCE mapped;
    m_context->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    *reinterpret_cast<XMMATRIX*>(mapped.pData) = XMMatrixTranspose(mvp);
    m_context->Unmap(m_cb.Get(), 0);

    UINT stride = sizeof(HostVertex);
    UINT offset = 0;
    m_context->IASetInputLayout(m_layout.Get());
    m_context->IASetVertexBuffers(0, 1, m_vb.GetAddressOf(), &stride, &offset);
    m_context->IASetIndexBuffer(m_ib.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    m_context->VSSetShader(m_vs.Get(), nullptr, 0);
    m_context->VSSetConstantBuffers(0, 1, m_cb.GetAddressOf());
    m_context->PSSetShader(m_ps.Get(), nullptr, 0);

    m_context->DrawIndexed(m_indexCount, 0, 0);

    m_swapChain->Present(1, 0);
}

void D3D11HostApp::Run(int frameLimit) {
    MSG msg{};
    int frames = 0;
    float angle = 0.0f;

    while (true) {
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return;
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }

        Render(angle);
        angle += 0.02f;
        frames++;

        // 模拟测试：第 30 帧主动测试窗口大小调整
        if (frames == 30) {
            std::cout << "[Host Test] Triggering programmatic window resize to 1024x768..." << std::endl;
            SetWindowPos(m_hWnd, nullptr, 0, 0, 1024, 768, SWP_NOMOVE | SWP_NOZORDER);
        }

        if (frameLimit > 0 && frames >= frameLimit) {
            std::cout << "[Host Test] Frame limit of " << frameLimit << " reached. Exiting normally." << std::endl;
            break;
        }

        Sleep(16);
    }
}

void D3D11HostApp::Cleanup() {
    if (m_hDll) {
        if (m_pfnShutdown && m_dllInitialized) {
            std::cout << "[Host] Calling BF1VR_Shutdown on DLL before unloading..." << std::endl;
            m_pfnShutdown();
            m_dllInitialized = false;
        }
        std::cout << "[Host] Calling FreeLibrary on DLL handle..." << std::endl;
        FreeLibrary(m_hDll);
        m_hDll = nullptr;
        std::cout << "[Host] FreeLibrary executed successfully." << std::endl;
    }

    if (m_hWnd) {
        DestroyWindow(m_hWnd);
        m_hWnd = nullptr;
    }
}

int main(int argc, char* argv[]) {
    std::cout << "======================================================" << std::endl;
    std::cout << "   Battlefield 1 VR Mod - P05 D3D11 Host & DLL Lab" << std::endl;
    std::cout << "======================================================" << std::endl;

    int frameLimit = 0;
    std::wstring dllPath = L"bf1vr.dll";

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--auto-test") {
            frameLimit = 60; // 自动跑 60 帧测试（包含第 30 帧的 resize 测试）
        } else if (arg == "--dll" && i + 1 < argc) {
            std::string p = argv[++i];
            dllPath = std::wstring(p.begin(), p.end());
        }
    }

    // 解析 DLL 绝对路径
    wchar_t absDllPath[MAX_PATH];
    if (GetFullPathNameW(dllPath.c_str(), MAX_PATH, absDllPath, nullptr) > 0) {
        dllPath = absDllPath;
    }

    D3D11HostApp app;
    if (!app.Initialize(GetModuleHandle(nullptr), 800, 600, dllPath)) {
        std::cerr << "[Host Fatal] Initialization failed." << std::endl;
        return 1;
    }

    app.Run(frameLimit);
    app.Cleanup();

    std::cout << "[Host] P05 Test execution completed successfully." << std::endl;
    return 0;
}
