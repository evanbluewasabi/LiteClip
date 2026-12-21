// LiteClip test game: a Direct3D 11 window with a tunable pixel-shader workload, animated content,
// optional quiet audio, and per-second frame-rate logging. Used by the end-to-end tests (as a
// "Steam game" when copied into a steamapps\common folder) and by the gameplay-impact benchmark.
//
// Options: --load N        shader loop iterations per pixel (default 48)
//          --fps-file P    append "t=<s> fps=<n>" every second, and "avg_fps=<x>" at exit
//          --exit-after S  close after S seconds
//          --audio         play a quiet 440 Hz beep (100 ms every second) through the default device
//          --tone HZ       beep frequency (default 440)
//          --vsync         present with vsync (default: uncapped)
//          --size WxH      client size (default 1280x720)
//          --pos X,Y       window position
//          --minimized     start minimized without taking focus (audio-only tests)

#include <windows.h>
#include <audioclient.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <mmdeviceapi.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

struct Options {
    int load = 48;
    std::wstring fpsFile;
    double exitAfter = 0;
    bool audio = false;
    double tone = 440.0;
    bool vsync = false;
    bool minimized = false;
    int width = 1280, height = 720;
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
};

Options Parse() {
    Options o;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--load") o.load = _wtoi(next().c_str());
        else if (a == L"--fps-file") o.fpsFile = next();
        else if (a == L"--exit-after") o.exitAfter = _wtof(next().c_str());
        else if (a == L"--audio") o.audio = true;
        else if (a == L"--tone") o.tone = _wtof(next().c_str());
        else if (a == L"--vsync") o.vsync = true;
        else if (a == L"--minimized") o.minimized = true;
        else if (a == L"--size") swscanf_s(next().c_str(), L"%dx%d", &o.width, &o.height);
        else if (a == L"--pos") swscanf_s(next().c_str(), L"%d,%d", &o.x, &o.y);
    }
    LocalFree(argv);
    return o;
}

const char kShader[] = R"(
cbuffer Params : register(b0) { float time; float load; float width; float height; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 PSMain(VSOut i) : SV_Target {
    float2 p = i.uv * float2(width / height, 1.0);
    float acc = 0;
    [loop] for (int k = 0; k < (int)load; ++k) {
        float f = 1.0 + k * 0.37;
        acc += sin(p.x * f * 6.1 + time * 1.3) * cos(p.y * f * 4.7 - time * 0.9) / f;
    }
    float3 col = 0.5 + 0.5 * cos(time * 0.5 + acc + float3(0, 2, 4));
    // A moving white bar makes motion obvious in captured clips.
    float bar = abs(frac(time * 0.25) - i.uv.x) < 0.01 ? 1.0 : 0.0;
    return float4(lerp(col * 0.8, float3(1, 1, 1), bar), 1);
}
)";

struct Params {
    float time, load, width, height;
};

std::atomic<bool> g_quit{false};

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CLOSE:
            g_quit = true;
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void AudioThread(double tone) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client))) {
        CoUninitialize();
        return;
    }
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = 48000;
    fmt.wBitsPerSample = 32;
    fmt.nBlockAlign = 8;
    fmt.nAvgBytesPerSec = 48000 * 8;
    const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 2000000, 0, &fmt, nullptr)) ||
        FAILED(client->GetService(IID_PPV_ARGS(&render)))) {
        CoUninitialize();
        return;
    }
    UINT32 bufferFrames = 0;
    client->GetBufferSize(&bufferFrames);
    client->Start();
    uint64_t pos = 0;
    while (!g_quit) {
        UINT32 padding = 0;
        client->GetCurrentPadding(&padding);
        const UINT32 avail = bufferFrames - padding;
        BYTE* data = nullptr;
        if (avail > 0 && SUCCEEDED(render->GetBuffer(avail, &data))) {
            auto* f = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < avail; ++i, ++pos) {
                const bool on = (pos % 48000) < 4800;
                const float v = on ? 0.03f * static_cast<float>(std::sin(2 * 3.14159265 * tone * pos / 48000.0)) : 0.0f;
                f[i * 2] = v;
                f[i * 2 + 1] = v;
            }
            render->ReleaseBuffer(avail, 0);
        }
        Sleep(20);
    }
    client->Stop();
    CoUninitialize();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    const Options opt = Parse();
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"LiteClipTestGame";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    const DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    RECT rc{0, 0, opt.width, opt.height};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, GetDpiForSystem());
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"LiteClip Test Game", style, opt.x, opt.y, rc.right - rc.left,
                                rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, &ctx)))
        return 2;
    ComPtr<IDXGIDevice> dxgiDev;
    device.As(&dxgiDev);
    ComPtr<IDXGIAdapter> adapter;
    dxgiDev->GetAdapter(&adapter);
    ComPtr<IDXGIFactory2> factory;
    adapter->GetParent(IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = static_cast<UINT>(opt.width);
    sd.Height = static_cast<UINT>(opt.height);
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    ComPtr<IDXGISwapChain1> swap;
    if (FAILED(factory->CreateSwapChainForHwnd(device.Get(), hwnd, &sd, nullptr, nullptr, &swap))) {
        sd.Flags = 0;
        if (FAILED(factory->CreateSwapChainForHwnd(device.Get(), hwnd, &sd, nullptr, nullptr, &swap))) return 3;
    }
    const bool tearing = sd.Flags != 0;
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    ComPtr<ID3D11Texture2D> back;
    swap->GetBuffer(0, IID_PPV_ARGS(&back));
    ComPtr<ID3D11RenderTargetView> rtv;
    device->CreateRenderTargetView(back.Get(), nullptr, &rtv);

    ComPtr<ID3DBlob> vsb, psb, err;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "testgame", nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsb, &err)) ||
        FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "testgame", nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psb, &err)))
        return 4;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs);
    device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps);
    D3D11_BUFFER_DESC bd{sizeof(Params), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    ComPtr<ID3D11Buffer> cb;
    device->CreateBuffer(&bd, nullptr, &cb);

    if (opt.minimized) {
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);  // audio-only use: never takes focus
    } else {
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
    }
    std::thread audio;
    if (opt.audio) audio = std::thread(AudioThread, opt.tone);

    FILE* fpsFile = nullptr;
    if (!opt.fpsFile.empty()) _wfopen_s(&fpsFile, opt.fpsFile.c_str(), L"a");
    LARGE_INTEGER freq, start, now, lastReport;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    lastReport = start;
    uint64_t frames = 0, framesSinceReport = 0;

    MSG msg{};
    while (!g_quit) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) g_quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_quit) break;
        QueryPerformanceCounter(&now);
        const double t = double(now.QuadPart - start.QuadPart) / freq.QuadPart;
        if (opt.exitAfter > 0 && t >= opt.exitAfter) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        // Skip rendering while minimized (as games do) but keep the loop responsive.
        if (IsIconic(hwnd)) {
            Sleep(16);
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            Params p{static_cast<float>(t), static_cast<float>(opt.load), static_cast<float>(opt.width),
                     static_cast<float>(opt.height)};
            memcpy(m.pData, &p, sizeof(p));
            ctx->Unmap(cb.Get(), 0);
        }
        D3D11_VIEWPORT vp{0, 0, static_cast<float>(opt.width), static_cast<float>(opt.height), 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
        ctx->Draw(3, 0);
        swap->Present(opt.vsync ? 1 : 0, (!opt.vsync && tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0);
        ++frames;
        ++framesSinceReport;
        const double sinceReport = double(now.QuadPart - lastReport.QuadPart) / freq.QuadPart;
        if (sinceReport >= 1.0) {
            if (fpsFile) {
                fprintf(fpsFile, "t=%.1f fps=%.1f\n", t, framesSinceReport / sinceReport);
                fflush(fpsFile);
            }
            framesSinceReport = 0;
            lastReport = now;
        }
    }
    QueryPerformanceCounter(&now);
    const double total = double(now.QuadPart - start.QuadPart) / freq.QuadPart;
    if (fpsFile) {
        fprintf(fpsFile, "avg_fps=%.1f frames=%llu seconds=%.1f\n", frames / total, frames, total);
        fclose(fpsFile);
    }
    g_quit = true;
    if (audio.joinable()) audio.join();
    return 0;
}
