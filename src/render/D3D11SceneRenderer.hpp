#pragma once

#include <d3d11.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <vector>
#include "../xr/XrActions.hpp"

namespace bf1vr::render {

using Microsoft::WRL::ComPtr;
using namespace DirectX;

struct Vertex {
    XMFLOAT3 position;
    XMFLOAT4 color;
};

struct ConstantBufferData {
    XMMATRIX modelViewProjection;
};

class D3D11SceneRenderer {
public:
    D3D11SceneRenderer() = default;
    ~D3D11SceneRenderer() = default;

    bool Initialize(ID3D11Device* device);

    // 渲染单眼视图
    void RenderEye(ID3D11DeviceContext* context,
                   ID3D11RenderTargetView* rtv,
                   ID3D11DepthStencilView* dsv,
                   uint32_t viewportWidth,
                   uint32_t viewportHeight,
                   const XMMATRIX& viewMatrix,
                   const XMMATRIX& projMatrix,
                   const xr::HandPoseState& leftHand,
                   const xr::HandPoseState& rightHand,
                   const XMMATRIX& worldFromTracking);

private:
    void BuildGridGeometry(std::vector<Vertex>& vertices);
    void BuildCubeGeometry(std::vector<Vertex>& vertices, const XMFLOAT3& center, const XMFLOAT3& size, const XMFLOAT4& color);
    void DrawMesh(ID3D11DeviceContext* context, ID3D11Buffer* vertexBuffer, UINT vertexCount, D3D11_PRIMITIVE_TOPOLOGY topology, const XMMATRIX& mvp);

    ComPtr<ID3D11VertexShader> m_vertexShader;
    ComPtr<ID3D11PixelShader> m_pixelShader;
    ComPtr<ID3D11InputLayout> m_inputLayout;
    ComPtr<ID3D11Buffer> m_constantBuffer;

    ComPtr<ID3D11RasterizerState> m_rasterizerState;
    ComPtr<ID3D11DepthStencilState> m_depthStencilState;

    ComPtr<ID3D11Buffer> m_gridVertexBuffer;
    UINT m_gridVertexCount = 0;

    ComPtr<ID3D11Buffer> m_cubeVertexBuffer;
    UINT m_cubeVertexCount = 0;

    ComPtr<ID3D11Buffer> m_handMarkerVertexBuffer;
    UINT m_handMarkerVertexCount = 0;
};

} // namespace bf1vr::render
