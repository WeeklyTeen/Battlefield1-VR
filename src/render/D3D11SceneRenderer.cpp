#include "D3D11SceneRenderer.hpp"
#include "../math/XrMath.hpp"
#include <d3dcompiler.h>
#include <iostream>

namespace bf1vr::render {

static const char* g_shaderHLSL = R"(
cbuffer SceneConstantBuffer : register(b0)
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

bool D3D11SceneRenderer::Initialize(ID3D11Device* device) {
    ComPtr<ID3DBlob> vsBlob;
    ComPtr<ID3DBlob> psBlob;
    ComPtr<ID3DBlob> errorBlob;

    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    flags |= D3DCOMPILE_DEBUG;
#endif

    HRESULT hr = D3DCompile(g_shaderHLSL, strlen(g_shaderHLSL), nullptr, nullptr, nullptr, "VSMain", "vs_5_0", flags, 0, &vsBlob, &errorBlob);
    if (FAILED(hr)) {
        if (errorBlob) {
            std::cerr << "[Renderer] VS compilation error: " << (char*)errorBlob->GetBufferPointer() << std::endl;
        }
        return false;
    }

    hr = D3DCompile(g_shaderHLSL, strlen(g_shaderHLSL), nullptr, nullptr, nullptr, "PSMain", "ps_5_0", flags, 0, &psBlob, &errorBlob);
    if (FAILED(hr)) {
        if (errorBlob) {
            std::cerr << "[Renderer] PS compilation error: " << (char*)errorBlob->GetBufferPointer() << std::endl;
        }
        return false;
    }

    hr = device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vertexShader);
    if (FAILED(hr)) return false;

    hr = device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_pixelShader);
    if (FAILED(hr)) return false;

    // Input Layout
    D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color),    D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };

    hr = device->CreateInputLayout(layoutDesc, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_inputLayout);
    if (FAILED(hr)) return false;

    // 常量缓冲区 (MVP 矩阵)
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(ConstantBufferData);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = device->CreateBuffer(&cbDesc, nullptr, &m_constantBuffer);
    if (FAILED(hr)) return false;

    // 光栅化与深度状态
    D3D11_RASTERIZER_DESC rastDesc{};
    rastDesc.FillMode = D3D11_FILL_SOLID;
    rastDesc.CullMode = D3D11_CULL_NONE; // 网格线与标记双面可见
    rastDesc.DepthClipEnable = TRUE;
    device->CreateRasterizerState(&rastDesc, &m_rasterizerState);

    D3D11_DEPTH_STENCIL_DESC depthDesc{};
    depthDesc.DepthEnable = TRUE;
    depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    depthDesc.DepthFunc = D3D11_COMPARISON_LESS;
    device->CreateDepthStencilState(&depthDesc, &m_depthStencilState);

    // 1. 生成地面网格几何体
    std::vector<Vertex> gridVerts;
    BuildGridGeometry(gridVerts);
    m_gridVertexCount = static_cast<UINT>(gridVerts.size());

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = static_cast<UINT>(sizeof(Vertex) * gridVerts.size());
    vbDesc.Usage = D3D11_USAGE_IMMUTABLE;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vbData{ gridVerts.data() };
    hr = device->CreateBuffer(&vbDesc, &vbData, &m_gridVertexBuffer);
    if (FAILED(hr)) return false;

    // 2. 生成已知尺寸参考箱（中央 0.5m x 0.5m x 0.5m 立方体台座与测试体）
    std::vector<Vertex> cubeVerts;
    // 台座：位于 (0, 0.25m, -2.0m)，尺寸 0.5m
    BuildCubeGeometry(cubeVerts, XMFLOAT3(0.0f, 0.25f, -2.0f), XMFLOAT3(0.5f, 0.5f, 0.5f), XMFLOAT4(0.2f, 0.7f, 0.9f, 1.0f));
    // 10cm 精确标定块：位于台座顶部 (0, 0.55f, -2.0m)，边长正好 10 cm (0.1m)
    BuildCubeGeometry(cubeVerts, XMFLOAT3(0.0f, 0.55f, -2.0f), XMFLOAT3(0.1f, 0.1f, 0.1f), XMFLOAT4(1.0f, 0.8f, 0.1f, 1.0f));
    // 侧边 1m 标杆：位于 (-1.5m, 0.5m, -2.0m)
    BuildCubeGeometry(cubeVerts, XMFLOAT3(-1.5f, 0.5f, -2.0f), XMFLOAT3(0.1f, 1.0f, 0.1f), XMFLOAT4(0.3f, 0.9f, 0.3f, 1.0f));
    // 侧边 1m 标杆：位于 ( 1.5m, 0.5m, -2.0m)
    BuildCubeGeometry(cubeVerts, XMFLOAT3( 1.5f, 0.5f, -2.0f), XMFLOAT3(0.1f, 1.0f, 0.1f), XMFLOAT4(0.9f, 0.3f, 0.3f, 1.0f));

    m_cubeVertexCount = static_cast<UINT>(cubeVerts.size());
    vbDesc.ByteWidth = static_cast<UINT>(sizeof(Vertex) * cubeVerts.size());
    vbData.pSysMem = cubeVerts.data();
    hr = device->CreateBuffer(&vbDesc, &vbData, &m_cubeVertexBuffer);
    if (FAILED(hr)) return false;

    // 3. 手部控制器标记（小长方体与红绿蓝指示轴）
    std::vector<Vertex> handVerts;
    BuildCubeGeometry(handVerts, XMFLOAT3(0.0f, 0.0f, 0.0f), XMFLOAT3(0.06f, 0.04f, 0.12f), XMFLOAT4(0.8f, 0.8f, 0.8f, 1.0f));
    // 枪口/朝向指示轴线 (前向 -Z 轴长 0.25m 绿色射线)
    handVerts.push_back({ XMFLOAT3(0.0f, 0.0f, 0.0f), XMFLOAT4(0.0f, 1.0f, 0.0f, 1.0f) });
    handVerts.push_back({ XMFLOAT3(0.0f, 0.0f, -0.25f), XMFLOAT4(0.0f, 1.0f, 0.0f, 1.0f) });

    m_handMarkerVertexCount = static_cast<UINT>(handVerts.size());
    vbDesc.ByteWidth = static_cast<UINT>(sizeof(Vertex) * handVerts.size());
    vbData.pSysMem = handVerts.data();
    hr = device->CreateBuffer(&vbDesc, &vbData, &m_handMarkerVertexBuffer);
    if (FAILED(hr)) return false;

    std::cout << "[Renderer] D3D11SceneRenderer initialized successfully." << std::endl;
    return true;
}

void D3D11SceneRenderer::BuildGridGeometry(std::vector<Vertex>& vertices) {
    const float halfSize = 5.0f; // 10m x 10m 网格
    const float minorStep = 0.1f; // 10cm 细线
    const float majorStep = 1.0f; // 1m 主线

    // 绘制 10cm 细线 (浅灰色)
    for (float x = -halfSize; x <= halfSize + 1e-4f; x += minorStep) {
        bool isMajor = std::fabs(std::fmod(std::fabs(x) + 0.01f, majorStep)) < 0.02f;
        XMFLOAT4 col = isMajor ? XMFLOAT4(0.45f, 0.45f, 0.45f, 1.0f) : XMFLOAT4(0.18f, 0.18f, 0.18f, 1.0f);
        if (std::fabs(x) < 0.01f) col = XMFLOAT4(0.1f, 0.3f, 0.9f, 1.0f); // Z 轴 (蓝色)

        vertices.push_back({ XMFLOAT3(x, 0.0f, -halfSize), col });
        vertices.push_back({ XMFLOAT3(x, 0.0f,  halfSize), col });
    }

    for (float z = -halfSize; z <= halfSize + 1e-4f; z += minorStep) {
        bool isMajor = std::fabs(std::fmod(std::fabs(z) + 0.01f, majorStep)) < 0.02f;
        XMFLOAT4 col = isMajor ? XMFLOAT4(0.45f, 0.45f, 0.45f, 1.0f) : XMFLOAT4(0.18f, 0.18f, 0.18f, 1.0f);
        if (std::fabs(z) < 0.01f) col = XMFLOAT4(0.9f, 0.2f, 0.2f, 1.0f); // X 轴 (红色)

        vertices.push_back({ XMFLOAT3(-halfSize, 0.0f, z), col });
        vertices.push_back({ XMFLOAT3( halfSize, 0.0f, z), col });
    }
}

void D3D11SceneRenderer::BuildCubeGeometry(std::vector<Vertex>& vertices, const XMFLOAT3& center, const XMFLOAT3& size, const XMFLOAT4& color) {
    float hx = size.x * 0.5f;
    float hy = size.y * 0.5f;
    float hz = size.z * 0.5f;

    XMFLOAT3 p[8] = {
        { center.x - hx, center.y - hy, center.z - hz },
        { center.x + hx, center.y - hy, center.z - hz },
        { center.x + hx, center.y + hy, center.z - hz },
        { center.x - hx, center.y + hy, center.z - hz },
        { center.x - hx, center.y - hy, center.z + hz },
        { center.x + hx, center.y - hy, center.z + hz },
        { center.x + hx, center.y + hy, center.z + hz },
        { center.x - hx, center.y + hy, center.z + hz }
    };

    // 12 个线框
    int edges[12][2] = {
        {0,1}, {1,2}, {2,3}, {3,0},
        {4,5}, {5,6}, {6,7}, {7,4},
        {0,4}, {1,5}, {2,6}, {3,7}
    };

    for (auto& e : edges) {
        vertices.push_back({ p[e[0]], color });
        vertices.push_back({ p[e[1]], color });
    }
}

void D3D11SceneRenderer::DrawMesh(ID3D11DeviceContext* context, ID3D11Buffer* vertexBuffer, UINT vertexCount, D3D11_PRIMITIVE_TOPOLOGY topology, const XMMATRIX& mvp) {
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr = context->Map(m_constantBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (SUCCEEDED(hr)) {
        ConstantBufferData* cb = static_cast<ConstantBufferData*>(mapped.pData);
        // DirectXMath 行向量在 HLSL mul(v, M) 时与 C++ 内存布局一致
        cb->modelViewProjection = mvp;
        context->Unmap(m_constantBuffer.Get(), 0);
    }

    UINT stride = sizeof(Vertex);
    UINT offset = 0;
    context->IASetVertexBuffers(0, 1, &vertexBuffer, &stride, &offset);
    context->IASetPrimitiveTopology(topology);
    context->Draw(vertexCount, 0);
}

void D3D11SceneRenderer::RenderEye(ID3D11DeviceContext* context,
                                   ID3D11RenderTargetView* rtv,
                                   ID3D11DepthStencilView* dsv,
                                   uint32_t viewportWidth,
                                   uint32_t viewportHeight,
                                   const XMMATRIX& viewMatrix,
                                   const XMMATRIX& projMatrix,
                                   const xr::HandPoseState& leftHand,
                                   const xr::HandPoseState& rightHand,
                                   const XMMATRIX& worldFromTracking) {
    D3D11_VIEWPORT vp{};
    vp.Width = static_cast<float>(viewportWidth);
    vp.Height = static_cast<float>(viewportHeight);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    context->RSSetViewports(1, &vp);

    context->OMSetRenderTargets(1, &rtv, dsv);

    // 清空背景为深灰蓝
    const float clearColor[4] = { 0.03f, 0.04f, 0.06f, 1.0f };
    context->ClearRenderTargetView(rtv, clearColor);
    context->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    context->IASetInputLayout(m_inputLayout.Get());
    context->VSSetShader(m_vertexShader.Get(), nullptr, 0);
    context->PSSetShader(m_pixelShader.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, m_constantBuffer.GetAddressOf());
    context->RSSetState(m_rasterizerState.Get());
    context->OMSetDepthStencilState(m_depthStencilState.Get(), 0);

    XMMATRIX vpMatrix = viewMatrix * projMatrix;

    // 1. 绘制地面网格 (世界空间矩阵为世界原点)
    DrawMesh(context, m_gridVertexBuffer.Get(), m_gridVertexCount, D3D11_PRIMITIVE_TOPOLOGY_LINELIST, vpMatrix);

    // 2. 绘制参考物体
    DrawMesh(context, m_cubeVertexBuffer.Get(), m_cubeVertexCount, D3D11_PRIMITIVE_TOPOLOGY_LINELIST, vpMatrix);

    // 3. 绘制左手控制器标记
    if (leftHand.isActive && leftHand.isPoseValid) {
        XMMATRIX localHand = math::PoseToMatrix(leftHand.pose);
        XMMATRIX worldHand = localHand * worldFromTracking;
        XMMATRIX mvp = worldHand * vpMatrix;
        DrawMesh(context, m_handMarkerVertexBuffer.Get(), m_handMarkerVertexCount, D3D11_PRIMITIVE_TOPOLOGY_LINELIST, mvp);
    }

    // 4. 绘制右手控制器标记
    if (rightHand.isActive && rightHand.isPoseValid) {
        XMMATRIX localHand = math::PoseToMatrix(rightHand.pose);
        XMMATRIX worldHand = localHand * worldFromTracking;
        XMMATRIX mvp = worldHand * vpMatrix;
        DrawMesh(context, m_handMarkerVertexBuffer.Get(), m_handMarkerVertexCount, D3D11_PRIMITIVE_TOPOLOGY_LINELIST, mvp);
    }
}

} // namespace bf1vr::render
