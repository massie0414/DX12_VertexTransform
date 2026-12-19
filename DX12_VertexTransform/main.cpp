// =============================================================================
// DirectX 12 頂点変換サンプル
//
// ライティング・テクスチャ等は一切使わず、
//   ワールド行列 × ビュー行列 × プロジェクション行列
// による「頂点変換」だけで回転する立方体を描画します。
//
// 変換行列はルート定数 (32bit x 16 = float4x4) で頂点シェーダに渡します。
// =============================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <DirectXMath.h>
#include <stdexcept>
#include <string>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;
using namespace DirectX;

// -----------------------------------------------------------------------------
// 定数
// -----------------------------------------------------------------------------
static constexpr UINT kWidth       = 1280;
static constexpr UINT kHeight      = 720;
static constexpr UINT kFrameCount  = 2;   // ダブルバッファ

// -----------------------------------------------------------------------------
// シェーダ (HLSL) ― 頂点変換のみ
// -----------------------------------------------------------------------------
static const char kShaderSource[] = R"(
cbuffer Transform : register(b0)
{
    float4x4 gWorldViewProj;   // ワールド・ビュー・プロジェクション合成行列
};

struct VSInput
{
    float3 position : POSITION;
    float4 color    : COLOR;
};

struct VSOutput
{
    float4 position : SV_POSITION;
    float4 color    : COLOR;
};

// 頂点シェーダ: 頂点をクリップ空間へ変換するだけ
VSOutput VSMain(VSInput input)
{
    VSOutput output;
    output.position = mul(float4(input.position, 1.0f), gWorldViewProj);
    output.color    = input.color;
    return output;
}

// ピクセルシェーダ: 頂点カラーをそのまま出力
float4 PSMain(VSOutput input) : SV_TARGET
{
    return input.color;
}
)";

// -----------------------------------------------------------------------------
// ユーティリティ
// -----------------------------------------------------------------------------
static void ThrowIfFailed(HRESULT hr, const char* what)
{
    if (FAILED(hr))
    {
        char buf[256];
        sprintf_s(buf, "%s failed (HRESULT = 0x%08X)", what, static_cast<unsigned>(hr));
        throw std::runtime_error(buf);
    }
}
#define HR(x) ThrowIfFailed((x), #x)

struct Vertex
{
    XMFLOAT3 position;
    XMFLOAT4 color;
};

// -----------------------------------------------------------------------------
// アプリケーション
// -----------------------------------------------------------------------------
class App
{
public:
    void Initialize(HWND hwnd);
    void Render();
    void Finalize();

private:
    void CreateDevice();
    void CreateSwapChain(HWND hwnd);
    void CreateDescriptorHeapsAndTargets();
    void CreatePipeline();
    void CreateGeometry();
    void WaitForGpu();
    void MoveToNextFrame();

    // デバイス・コマンド関連
    ComPtr<IDXGIFactory6>             m_factory;
    ComPtr<ID3D12Device>              m_device;
    ComPtr<ID3D12CommandQueue>        m_queue;
    ComPtr<ID3D12CommandAllocator>    m_allocators[kFrameCount];
    ComPtr<ID3D12GraphicsCommandList> m_cmdList;
    ComPtr<IDXGISwapChain3>           m_swapChain;

    // レンダーターゲット・深度
    ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    ComPtr<ID3D12Resource>       m_renderTargets[kFrameCount];
    ComPtr<ID3D12Resource>       m_depthBuffer;
    UINT                         m_rtvStride = 0;

    // パイプライン
    ComPtr<ID3D12RootSignature> m_rootSignature;
    ComPtr<ID3D12PipelineState> m_pso;

    // ジオメトリ
    ComPtr<ID3D12Resource>   m_vertexBuffer;
    ComPtr<ID3D12Resource>   m_indexBuffer;
    D3D12_VERTEX_BUFFER_VIEW m_vbView{};
    D3D12_INDEX_BUFFER_VIEW  m_ibView{};
    UINT                     m_indexCount = 0;

    // 同期
    ComPtr<ID3D12Fence> m_fence;
    UINT64              m_fenceValues[kFrameCount]{};
    HANDLE              m_fenceEvent = nullptr;
    UINT                m_frameIndex = 0;

    D3D12_VIEWPORT m_viewport{ 0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f };
    D3D12_RECT     m_scissor{ 0, 0, LONG(kWidth), LONG(kHeight) };

    ULONGLONG m_startTick = 0;
};

void App::Initialize(HWND hwnd)
{
    CreateDevice();
    CreateSwapChain(hwnd);
    CreateDescriptorHeapsAndTargets();
    CreatePipeline();
    CreateGeometry();
    m_startTick = GetTickCount64();
}

void App::CreateDevice()
{
    UINT factoryFlags = 0;
#if defined(_DEBUG)
    // デバッグレイヤー有効化 (グラフィックスツールが入っていれば)
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        debug->EnableDebugLayer();
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    HR(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)));

    // 高性能アダプタから順に D3D12 デバイス作成を試す
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0;
         m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                               IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
         ++i)
    {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
            break;
    }
    if (!m_device)
    {
        // 見つからなければ WARP (ソフトウェア) にフォールバック
        ComPtr<IDXGIAdapter> warp;
        HR(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
        HR(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)));
    }

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    HR(m_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_queue)));

    for (UINT i = 0; i < kFrameCount; ++i)
        HR(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocators[i])));

    HR(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(),
                                   nullptr, IID_PPV_ARGS(&m_cmdList)));
    HR(m_cmdList->Close());

    HR(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)));
    m_fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent) throw std::runtime_error("CreateEvent failed");
}

void App::CreateSwapChain(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width            = kWidth;
    sd.Height           = kHeight;
    sd.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount      = kFrameCount;
    sd.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    ComPtr<IDXGISwapChain1> sc1;
    HR(m_factory->CreateSwapChainForHwnd(m_queue.Get(), hwnd, &sd, nullptr, nullptr, &sc1));
    HR(m_factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER));
    HR(sc1.As(&m_swapChain));
    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}

void App::CreateDescriptorHeapsAndTargets()
{
    // RTV
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = kFrameCount;
    HR(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)));
    m_rtvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < kFrameCount; ++i)
    {
        HR(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_renderTargets[i])));
        m_device->CreateRenderTargetView(m_renderTargets[i].Get(), nullptr, rtv);
        rtv.ptr += m_rtvStride;
    }

    // DSV
    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
    dsvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvDesc.NumDescriptors = 1;
    HR(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)));

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width            = kWidth;
    rd.Height           = kHeight;
    rd.DepthOrArraySize = 1;
    rd.MipLevels        = 1;
    rd.Format           = DXGI_FORMAT_D32_FLOAT;
    rd.SampleDesc.Count = 1;
    rd.Flags            = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE cv{};
    cv.Format             = DXGI_FORMAT_D32_FLOAT;
    cv.DepthStencil.Depth = 1.0f;

    HR(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                         D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv,
                                         IID_PPV_ARGS(&m_depthBuffer)));
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), nullptr,
                                     m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
}

void App::CreatePipeline()
{
    // ルートシグネチャ: b0 に 32bit 定数 x16 (= float4x4) のみ
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants.ShaderRegister = 0;
    param.Constants.RegisterSpace  = 0;
    param.Constants.Num32BitValues = 16;
    param.ShaderVisibility         = D3D12_SHADER_VISIBILITY_VERTEX;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters = 1;
    rsDesc.pParameters   = &param;
    rsDesc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> sigBlob, errBlob;
    HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
    if (FAILED(hr))
    {
        if (errBlob) OutputDebugStringA(static_cast<const char*>(errBlob->GetBufferPointer()));
        HR(hr);
    }
    HR(m_device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                     IID_PPV_ARGS(&m_rootSignature)));

    // シェーダコンパイル (ソース埋め込み)
    UINT compileFlags = 0;
#if defined(_DEBUG)
    compileFlags = D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
    auto compile = [&](const char* entry, const char* target) {
        ComPtr<ID3DBlob> code, err;
        HRESULT chr = D3DCompile(kShaderSource, sizeof(kShaderSource) - 1, "embedded.hlsl",
                                 nullptr, nullptr, entry, target, compileFlags, 0, &code, &err);
        if (FAILED(chr))
        {
            std::string msg = "Shader compile error:\n";
            if (err) msg += static_cast<const char*>(err->GetBufferPointer());
            throw std::runtime_error(msg);
        }
        return code;
    };
    ComPtr<ID3DBlob> vs = compile("VSMain", "vs_5_0");
    ComPtr<ID3DBlob> ps = compile("PSMain", "ps_5_0");

    // 入力レイアウト
    D3D12_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    // パイプラインステート
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature        = m_rootSignature.Get();
    pd.VS                    = { vs->GetBufferPointer(), vs->GetBufferSize() };
    pd.PS                    = { ps->GetBufferPointer(), ps->GetBufferSize() };
    pd.InputLayout           = { layout, _countof(layout) };
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.NumRenderTargets      = 1;
    pd.RTVFormats[0]         = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.DSVFormat             = DXGI_FORMAT_D32_FLOAT;
    pd.SampleDesc.Count      = 1;
    pd.SampleMask            = UINT_MAX;

    pd.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode        = D3D12_CULL_MODE_BACK;
    pd.RasterizerState.DepthClipEnable = TRUE;

    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    pd.DepthStencilState.DepthEnable    = TRUE;
    pd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    pd.DepthStencilState.DepthFunc      = D3D12_COMPARISON_FUNC_LESS;

    HR(m_device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&m_pso)));
}

void App::CreateGeometry()
{
    // 立方体 (8頂点 / 各頂点に色)
    const Vertex vertices[] = {
        { { -1.0f, -1.0f, -1.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } },
        { { -1.0f, +1.0f, -1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } },
        { { +1.0f, +1.0f, -1.0f }, { 1.0f, 1.0f, 0.0f, 1.0f } },
        { { +1.0f, -1.0f, -1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        { { -1.0f, -1.0f, +1.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } },
        { { -1.0f, +1.0f, +1.0f }, { 0.0f, 1.0f, 1.0f, 1.0f } },
        { { +1.0f, +1.0f, +1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
        { { +1.0f, -1.0f, +1.0f }, { 1.0f, 0.0f, 1.0f, 1.0f } },
    };
    // 時計回りが表面 (D3D 既定)
    const UINT16 indices[] = {
        0, 1, 2,  0, 2, 3,   // 前 (-Z)
        4, 6, 5,  4, 7, 6,   // 後 (+Z)
        4, 5, 1,  4, 1, 0,   // 左 (-X)
        3, 2, 6,  3, 6, 7,   // 右 (+X)
        1, 5, 6,  1, 6, 2,   // 上 (+Y)
        4, 0, 3,  4, 3, 7,   // 下 (-Y)
    };
    m_indexCount = _countof(indices);

    // 簡単のため UPLOAD ヒープに直接置く (静的な小さいデータなので十分)
    auto createUploadBuffer = [&](const void* data, UINT64 size, ComPtr<ID3D12Resource>& out) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;

        D3D12_RESOURCE_DESC rd{};
        rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width            = size;
        rd.Height           = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels        = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        HR(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                             D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                             IID_PPV_ARGS(&out)));
        void* mapped = nullptr;
        D3D12_RANGE noRead{ 0, 0 };
        HR(out->Map(0, &noRead, &mapped));
        memcpy(mapped, data, static_cast<size_t>(size));
        out->Unmap(0, nullptr);
    };

    createUploadBuffer(vertices, sizeof(vertices), m_vertexBuffer);
    m_vbView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
    m_vbView.SizeInBytes    = sizeof(vertices);
    m_vbView.StrideInBytes  = sizeof(Vertex);

    createUploadBuffer(indices, sizeof(indices), m_indexBuffer);
    m_ibView.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
    m_ibView.SizeInBytes    = sizeof(indices);
    m_ibView.Format         = DXGI_FORMAT_R16_UINT;
}

void App::Render()
{
    // ---- 頂点変換行列の計算 ----
    const float t = (GetTickCount64() - m_startTick) / 1000.0f;

    XMMATRIX world = XMMatrixRotationY(t) * XMMatrixRotationX(t * 0.5f);
    XMMATRIX view  = XMMatrixLookAtLH(XMVectorSet(0.0f, 0.0f, -6.0f, 1.0f),
                                      XMVectorSet(0.0f, 0.0f,  0.0f, 1.0f),
                                      XMVectorSet(0.0f, 1.0f,  0.0f, 0.0f));
    XMMATRIX proj  = XMMatrixPerspectiveFovLH(XMConvertToRadians(60.0f),
                                              float(kWidth) / float(kHeight), 0.1f, 100.0f);

    // HLSL の float4x4 は既定で列優先 (column_major) のため転置して渡す
    XMFLOAT4X4 wvp;
    XMStoreFloat4x4(&wvp, XMMatrixTranspose(world * view * proj));

    // ---- コマンド記録 ----
    HR(m_allocators[m_frameIndex]->Reset());
    HR(m_cmdList->Reset(m_allocators[m_frameIndex].Get(), m_pso.Get()));

    m_cmdList->SetGraphicsRootSignature(m_rootSignature.Get());
    m_cmdList->SetGraphicsRoot32BitConstants(0, 16, &wvp, 0);
    m_cmdList->RSSetViewports(1, &m_viewport);
    m_cmdList->RSSetScissorRects(1, &m_scissor);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource   = m_renderTargets[m_frameIndex].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
    m_cmdList->ResourceBarrier(1, &barrier);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(m_frameIndex) * m_rtvStride;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    m_cmdList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);

    const float clearColor[] = { 0.1f, 0.1f, 0.2f, 1.0f };
    m_cmdList->ClearRenderTargetView(rtv, clearColor, 0, nullptr);
    m_cmdList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_cmdList->IASetVertexBuffers(0, 1, &m_vbView);
    m_cmdList->IASetIndexBuffer(&m_ibView);
    m_cmdList->DrawIndexedInstanced(m_indexCount, 1, 0, 0, 0);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
    m_cmdList->ResourceBarrier(1, &barrier);

    HR(m_cmdList->Close());

    ID3D12CommandList* lists[] = { m_cmdList.Get() };
    m_queue->ExecuteCommandLists(1, lists);

    HR(m_swapChain->Present(1, 0));
    MoveToNextFrame();
}

void App::WaitForGpu()
{
    const UINT64 value = ++m_fenceValues[m_frameIndex];
    HR(m_queue->Signal(m_fence.Get(), value));
    HR(m_fence->SetEventOnCompletion(value, m_fenceEvent));
    WaitForSingleObject(m_fenceEvent, INFINITE);
}

void App::MoveToNextFrame()
{
    const UINT64 current = m_fenceValues[m_frameIndex];
    HR(m_queue->Signal(m_fence.Get(), current));

    m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();

    // 次に使うバッファの前回分が終わるまで待つ
    if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
    {
        HR(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent));
        WaitForSingleObject(m_fenceEvent, INFINITE);
    }
    m_fenceValues[m_frameIndex] = current + 1;
}

void App::Finalize()
{
    if (m_queue && m_fence) WaitForGpu();
    if (m_fenceEvent) CloseHandle(m_fenceEvent);
    m_fenceEvent = nullptr;
}

// -----------------------------------------------------------------------------
// ウィンドウ
// -----------------------------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(_In_ HINSTANCE hInst, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int nCmdShow)
{
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DX12VertexTransform";
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    RECT rc{ 0, 0, LONG(kWidth), LONG(kHeight) };
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"DirectX 12 - Vertex Transform", style,
                                CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return -1;

    App app;
    try
    {
        app.Initialize(hwnd);
        ShowWindow(hwnd, nCmdShow);

        MSG msg{};
        while (msg.message != WM_QUIT)
        {
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            else
            {
                app.Render();
            }
        }
        app.Finalize();
        return static_cast<int>(msg.wParam);
    }
    catch (const std::exception& e)
    {
        MessageBoxA(nullptr, e.what(), "Error", MB_OK | MB_ICONERROR);
        app.Finalize();
        return -1;
    }
}
