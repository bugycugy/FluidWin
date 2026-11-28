// Laboratorio interattivo Liquid Glass & Divisione Gelatinosa per FluidWin.
// Eseguibile autonomo senza ganci di sistema ne' mutex condivisi: puo' girare accanto a FluidWin attivo
// per provare dal vivo soglia di divisione, rallentatore, tutti i 6 passaggi del disegno e l'ottica di Snell.

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>
#include "vetro_liquido.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

using Microsoft::WRL::ComPtr;

namespace {

double oraSecondi() {
    static const double freq = [] {
        LARGE_INTEGER q{};
        QueryPerformanceFrequency(&q);
        return double(q.QuadPart);
    }();
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / freq;
}

struct Cursore {
    const wchar_t* etichetta;
    const wchar_t* unita;
    float* valore;
    float minimo;
    float massimo;
    int decimali;
    D2D1_RECT_F barra{};
};

struct Bottone {
    int id;
    std::wstring testo;
    D2D1_RECT_F r{};
    bool attivo = false;
    bool accento = false;
};

struct AppLab {
    HWND hwnd = nullptr;
    float dpi = 1.0f;
    int clientW = 1440;
    int clientH = 900;

    // D3D11 + Direct2D + DirectWrite
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<ID2D1Bitmap1> targetD2D;
    ComPtr<ID2D1SolidColorBrush> pennello;
    ComPtr<IDWriteFactory> dwFactory;
    ComPtr<IDWriteTextFormat> fmtTitolo;
    ComPtr<IDWriteTextFormat> fmtNormale;
    ComPtr<IDWriteTextFormat> fmtPiccolo;
    ComPtr<IDWriteTextFormat> fmtBadge;
    ComPtr<IWICImagingFactory> wic;

    // Motore Liquid Glass condiviso con FluidWin
    vetroliquido::Motore motoreLiquido;
    ComPtr<ID2D1Bitmap1> bmpLenteD2D;   // vista Direct2D sul buffer 0 di scLente (oppure copia texture dedicata)
    ComPtr<ID3D11Texture2D> texLenteCopia;
    ComPtr<ID2D1Bitmap1> bmpLenteCopia;
    UINT lenteW = 0, lenteH = 0;

    // Sfondi per testare la rifrazione
    int indiceSfondo = 3;   // 0=Colline, 1=Seta, 2=Pastello, 3=Banco Ottico (griglia + carte), 4=Desktop reale
    ComPtr<ID2D1Bitmap1> bmpSfondo;
    std::vector<UINT> pixelSfondo;
    int sfondoW = 0, sfondoH = 0;
    bool sfondoSporco = true;

    // Parametri simulazione e taratura (predefiniti scelti dall'utente)
    float numIconeF = 10.0f;
    float sogliaSplit = 564.0f;
    float larghezzaCentro = 356.0f;
    float staccoCentro = 52.0f;
    float velocitaAnim = 1.35f;
    float sfocatura = 18.0f;
    float opacitaTinta = 28.0f;
    float luceBordo = 65.0f;
    vetroliquido::Ottica ottica{};

    bool temaScuro = true;
    int latoDock = 0;       // 0 = In basso, 3 = A destra

    // Stato animazione
    bool aperto = false;
    bool inMoto = false;
    bool manuale = false;   // true quando si usa lo scrubber o i tasti 1..6
    double progresso = 0.0;
    double tInizio = 0.0;
    bool direzioneApri = true;
    int faseScelta = -1;

    // Interazione UI
    std::vector<Cursore> cursori;
    std::vector<Bottone> bottoni;
    int cursoreAttivo = -1;
    bool trascinaProgresso = false;
    D2D1_RECT_F barraProgresso{};
    RECT rettDockSim{};
    RECT rettIconaCentroSim{};
    double tMessaggioSalvataggio = -10.0;
    std::wstring testoSalvataggio;
    float mouseX = -1000.0f, mouseY = -1000.0f;

    void impostaPredefiniti() {
        numIconeF = 10.0f;
        sogliaSplit = 564.0f;
        larghezzaCentro = 356.0f;
        staccoCentro = 52.0f;
        velocitaAnim = 1.35f;
        sfocatura = 18.0f;
        opacitaTinta = 28.0f;
        luceBordo = 65.0f;
        ottica = vetroliquido::Ottica{};
    }

    void leggiDaRegistro() {
        auto leggi = [](const wchar_t* nome, float& dest, float minV, float maxV) {
            DWORD val = 0, n = sizeof(val);
            if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\FluidWin\\LaboratorioVetro", nome,
                             RRF_RT_REG_DWORD, nullptr, &val, &n) == ERROR_SUCCESS) {
                dest = std::clamp(float(int(val)) / 1000.0f, minV, maxV);
            }
        };
        leggi(L"AppDockLab", numIconeF, 4.0f, 22.0f);
        leggi(L"SogliaSplit", sogliaSplit, 260.0f, 1600.0f);
        leggi(L"LarghezzaCentro", larghezzaCentro, 310.0f, 520.0f);
        leggi(L"StaccoCentro", staccoCentro, 12.0f, 96.0f);
        leggi(L"VelocitaSplit", velocitaAnim, 0.20f, 2.50f);
        leggi(L"Spessore", ottica.spessore, 8.0f, 140.0f);
        leggi(L"Bezel", ottica.bezel, 6.0f, 70.0f);
        leggi(L"IOR", ottica.ior, 1.05f, 2.95f);
        leggi(L"Dispersione", ottica.dispersione, 0.0f, 0.25f);
        leggi(L"Speculare", ottica.speculare, 0.0f, 1.5f);
        leggi(L"Viscosita", ottica.viscosita, 0.4f, 2.4f);
        leggi(L"SfocaturaLab", sfocatura, 0.0f, 36.0f);
    }

    void salvaSuRegistro() {
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\FluidWin\\LaboratorioVetro", 0, nullptr, 0,
                            KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
        auto scrivi = [&](const wchar_t* nome, float v) {
            const DWORD m = DWORD(int(std::lround(v * 1000.0f)));
            RegSetValueExW(k, nome, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&m), sizeof(m));
        };
        scrivi(L"AppDockLab", numIconeF);
        scrivi(L"SogliaSplit", sogliaSplit);
        scrivi(L"LarghezzaCentro", larghezzaCentro);
        scrivi(L"StaccoCentro", staccoCentro);
        scrivi(L"VelocitaSplit", velocitaAnim);
        scrivi(L"Spessore", ottica.spessore);
        scrivi(L"Bezel", ottica.bezel);
        scrivi(L"IOR", ottica.ior);
        scrivi(L"Dispersione", ottica.dispersione);
        scrivi(L"Speculare", ottica.speculare);
        scrivi(L"Viscosita", ottica.viscosita);
        scrivi(L"SfocaturaLab", sfocatura);
        RegCloseKey(k);
        tMessaggioSalvataggio = oraSecondi();
        testoSalvataggio = L"Salvato in HKCU\\Software\\FluidWin\\LaboratorioVetro!";
    }

    void collegaCursori() {
        cursori = {
            {L"App nel dock",        L"",   &numIconeF,          4.0f,   22.0f,  0, {}},
            {L"Soglia divisione",    L" px",&sogliaSplit,       300.0f, 1100.0f, 0, {}},
            {L"Larghezza Centro",    L" px",&larghezzaCentro,   320.0f,  480.0f, 0, {}},
            {L"Stacco finale",       L" px",&staccoCentro,       14.0f,   80.0f, 0, {}},
            {L"Velocità animazione", L"x",  &velocitaAnim,        0.20f,   2.20f,2, {}},
            {L"Rifrazione (IOR)",    L"",   &ottica.ior,          1.10f,   2.60f,2, {}},
            {L"Corona curva (Bezel)",L" px",&ottica.bezel,        6.0f,   56.0f, 0, {}},
            {L"Spessore lente",      L" px",&ottica.spessore,    12.0f,  120.0f, 0, {}},
            {L"Dispersione RGB",     L"",   &ottica.dispersione,  0.00f,   0.14f,3, {}},
            {L"Riflesso speculare",  L"",   &ottica.speculare,    0.00f,   1.20f,2, {}},
            {L"Viscosità goccia",    L"",   &ottica.viscosita,    0.50f,   2.20f,2, {}},
            {L"Sfocatura interna",   L" px",&sfocatura,           0.0f,   30.0f, 0, {}},
        };
    }

    bool inizializzaGrafica() {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL liv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL scelto{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, liv, 2,
                                     D3D11_SDK_VERSION, &dev, &scelto, &ctx))) return false;

        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory2;
        if (FAILED(dev.As(&dxgiDev)) || FAILED(dxgiDev->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(factory2.GetAddressOf())))) return false;

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = UINT(clientW);
        sd.Height = UINT(clientH);
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        if (FAILED(factory2->CreateSwapChainForHwnd(dev.Get(), hwnd, &sd, nullptr, nullptr, &swapChain))) return false;

        D2D1_FACTORY_OPTIONS fo{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                                     reinterpret_cast<void**>(d2dFactory.GetAddressOf())))) return false;
        if (FAILED(d2dFactory->CreateDevice(dxgiDev.Get(), &d2dDevice)) ||
            FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) return false;
        dc->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
        dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &pennello);

        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwFactory.GetAddressOf())))) return false;
        ricreaFont();

        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         __uuidof(IWICImagingFactory), reinterpret_cast<void**>(wic.GetAddressOf()));

        if (!motoreLiquido.inizializza(dev.Get(), ctx.Get())) return false;
        return ricreaBersaglioFinestra();
    }

    void ricreaFont() {
        if (!dwFactory) return;
        fmtTitolo.Reset(); fmtNormale.Reset(); fmtPiccolo.Reset(); fmtBadge.Reset();
        dwFactory->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 16.0f * dpi, L"it-IT", &fmtTitolo);
        dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f * dpi, L"it-IT", &fmtNormale);
        dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.2f * dpi, L"it-IT", &fmtPiccolo);
        dwFactory->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f * dpi, L"it-IT", &fmtBadge);
    }

    bool ricreaBersaglioFinestra() {
        if (!swapChain || !dc) return false;
        dc->SetTarget(nullptr);
        targetD2D.Reset();
        rtv.Reset();
        if (FAILED(swapChain->ResizeBuffers(2, UINT(std::max(64, clientW)), UINT(std::max(64, clientH)),
                                            DXGI_FORMAT_B8G8R8A8_UNORM, 0))) return false;
        ComPtr<ID3D11Texture2D> back;
        ComPtr<IDXGISurface> surf;
        if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(back.GetAddressOf()))) ||
            FAILED(dev->CreateRenderTargetView(back.Get(), nullptr, &rtv)) ||
            FAILED(back.As(&surf))) return false;

        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &targetD2D))) return false;
        sfondoSporco = true;
        return true;
    }

    bool assicuraCopiaLente(int w, int h) {
        const UINT uw = UINT(std::clamp(w, 16, 4096));
        const UINT uh = UINT(std::clamp(h, 16, 4096));
        if (texLenteCopia && bmpLenteCopia && uw <= lenteW && uh <= lenteH) return true;
        texLenteCopia.Reset();
        bmpLenteCopia.Reset();
        lenteW = std::min(4096u, std::max(uw, 512u));
        lenteH = std::min(4096u, std::max(uh, 512u));
        D3D11_TEXTURE2D_DESC td{};
        td.Width = lenteW; td.Height = lenteH;
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &texLenteCopia))) return false;
        ComPtr<IDXGISurface> surf;
        if (FAILED(texLenteCopia.As(&surf))) return false;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        return SUCCEEDED(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bmpLenteCopia));
    }

    bool caricaJpg(const wchar_t* percorsoRelativo, int w, int h) {
        if (!wic) return false;
        wchar_t mod[MAX_PATH]{};
        GetModuleFileNameW(nullptr, mod, MAX_PATH);
        std::wstring cartella = mod;
        const size_t pos = cartella.find_last_of(L"\\/");
        cartella = (pos == std::wstring::npos) ? L"." : cartella.substr(0, pos);
        const std::wstring file = cartella + L"\\" + percorsoRelativo;

        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> conv;
        if (FAILED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
            FAILED(dec->GetFrame(0, &frame)) ||
            FAILED(wic->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(), UINT(w), UINT(h), WICBitmapInterpolationModeCubic)) ||
            FAILED(wic->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone,
                                    nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
        pixelSfondo.resize(size_t(w) * size_t(h));
        if (FAILED(conv->CopyPixels(nullptr, UINT(w * 4), UINT(pixelSfondo.size() * 4),
                                    reinterpret_cast<BYTE*>(pixelSfondo.data())))) return false;
        for (UINT& p : pixelSfondo) p |= 0xFF000000u;
        return true;
    }

    void generaBancoOttico(int w, int h) {
        // Disegna con Direct2D una scena ad alto contrasto (sfumature vivaci, griglia fine, strisce e card con testo)
        // ideale per vedere a occhio nudo la curvatura di Snell sui bordi, sul collo a clessidra e sulla goccia!
        D3D11_TEXTURE2D_DESC td{};
        td.Width = UINT(w); td.Height = UINT(h);
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        ComPtr<ID3D11Texture2D> texGpu, texCpu;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &texGpu))) return;
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &texCpu))) return;

        ComPtr<IDXGISurface> surf;
        ComPtr<ID2D1Bitmap1> bers;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(texGpu.As(&surf)) || FAILED(dc->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &bers))) return;

        dc->SetTarget(bers.Get());
        dc->BeginDraw();
        dc->Clear(temaScuro ? D2D1::ColorF(0.065f, 0.085f, 0.145f, 1.0f) : D2D1::ColorF(0.91f, 0.94f, 0.98f, 1.0f));

        // Morbide bolle di colore sul fondo
        struct BollaCol { float rx, ry, rad; D2D1_COLOR_F col; };
        const BollaCol bolle[] = {
            {0.34f, 0.32f, 340.0f * dpi, temaScuro ? D2D1::ColorF(0.14f, 0.42f, 0.88f, 0.42f) : D2D1::ColorF(0.28f, 0.58f, 0.98f, 0.36f)},
            {0.66f, 0.58f, 310.0f * dpi, temaScuro ? D2D1::ColorF(0.76f, 0.22f, 0.56f, 0.38f) : D2D1::ColorF(0.95f, 0.42f, 0.68f, 0.34f)},
            {0.54f, 0.82f, 290.0f * dpi, temaScuro ? D2D1::ColorF(0.10f, 0.68f, 0.62f, 0.36f) : D2D1::ColorF(0.18f, 0.82f, 0.72f, 0.34f)},
            {0.82f, 0.26f, 250.0f * dpi, temaScuro ? D2D1::ColorF(0.92f, 0.54f, 0.16f, 0.30f) : D2D1::ColorF(0.98f, 0.70f, 0.25f, 0.32f)},
        };
        for (const auto& b : bolle) {
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, b.col},
                {1.0f, D2D1::ColorF(b.col.r, b.col.g, b.col.b, 0.0f)}
            };
            ComPtr<ID2D1GradientStopCollection> sc;
            ComPtr<ID2D1RadialGradientBrush> rb;
            if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &sc)) &&
                SUCCEEDED(dc->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties({w * b.rx, h * b.ry}, {0, 0}, b.rad, b.rad), sc.Get(), &rb))) {
                dc->FillEllipse({{w * b.rx, h * b.ry}, b.rad, b.rad}, rb.Get());
            }
        }

        // Griglia ottica fine (rende evidentissima la curvatura della lente di Snell ai bordi!)
        const float passo = std::round(34.0f * dpi);
        pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.09f) : D2D1::ColorF(0.10f, 0.16f, 0.28f, 0.11f));
        for (float x = passo; x < w; x += passo) dc->DrawLine({x, 0}, {x, float(h)}, pennello.Get(), 1.0f);
        for (float y = passo; y < h; y += passo) dc->DrawLine({0, y}, {float(w), y}, pennello.Get(), 1.0f);

        // Strisce e schede editoriali proprio dietro la zona in cui sale e si divide il Centro di controllo!
        const float cx = w * 0.60f;
        for (int i = 0; i < 5; ++i) {
            const float cy = h * (0.24f + i * 0.135f);
            const D2D1_RECT_F card = {cx - 290.0f * dpi, cy, cx + 290.0f * dpi, cy + 76.0f * dpi};
            pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.10f) : D2D1::ColorF(1, 1, 1, 0.72f));
            dc->FillRoundedRectangle({card, 14.0f * dpi, 14.0f * dpi}, pennello.Get());
            pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.18f) : D2D1::ColorF(0.1f, 0.15f, 0.25f, 0.15f));
            dc->DrawRoundedRectangle({card, 14.0f * dpi, 14.0f * dpi}, pennello.Get(), 1.0f * dpi);

            const D2D1_COLOR_F accenti[5] = {
                D2D1::ColorF(0.24f, 0.62f, 1.0f, 0.92f),
                D2D1::ColorF(0.96f, 0.38f, 0.56f, 0.92f),
                D2D1::ColorF(0.20f, 0.80f, 0.62f, 0.92f),
                D2D1::ColorF(0.98f, 0.68f, 0.20f, 0.92f),
                D2D1::ColorF(0.68f, 0.46f, 0.98f, 0.92f),
            };
            pennello->SetColor(accenti[i]);
            dc->FillRoundedRectangle({{card.left + 16 * dpi, card.top + 16 * dpi, card.left + 60 * dpi, card.bottom - 16 * dpi},
                                      10 * dpi, 10 * dpi}, pennello.Get());

            pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.88f) : D2D1::ColorF(0.08f, 0.10f, 0.16f, 0.88f));
            const wchar_t* righe[5] = {
                L"RIFRAZIONE DI SNELL  •  Osserva come i bordi piegano questa riga!",
                L"PASSAGGIO 3 & 4  •  Spalle gelatinose e collo viscoso a clessidra",
                L"PASSAGGIO 5  •  Tensione superficiale e distacco con effetto goccia",
                L"CONVEX SQUIRCLE  •  h(t) = (1 - (1 - t)^4)^(1/4) + Dispersione RGB",
                L"DOCK DI FLUIDWIN  •  Sotto soglia unito, sopra soglia diviso in due"
            };
            if (fmtTitolo) {
                D2D1_RECT_F tr = {card.left + 76 * dpi, card.top + 24 * dpi, card.right - 16 * dpi, card.bottom - 12 * dpi};
                dc->DrawText(righe[i], UINT32(std::wcslen(righe[i])), fmtNormale.Get(), tr, pennello.Get());
            }
        }
        dc->EndDraw();
        dc->SetTarget(targetD2D.Get());

        ctx->CopyResource(texCpu.Get(), texGpu.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(ctx->Map(texCpu.Get(), 0, D3D11_MAP_READ, 0, &map))) {
            pixelSfondo.resize(size_t(w) * size_t(h));
            for (int y = 0; y < h; ++y) {
                std::memcpy(&pixelSfondo[size_t(y) * w],
                            static_cast<const BYTE*>(map.pData) + size_t(y) * map.RowPitch,
                            size_t(w) * 4);
            }
            ctx->Unmap(texCpu.Get(), 0);
        }
    }

    void catturaDesktopVero(int w, int h) {
        POINT orig{0, 0};
        ClientToScreen(hwnd, &orig);
        ShowWindow(hwnd, SW_HIDE);
        Sleep(35);
        HDC sch = GetDC(nullptr);
        HDC mem = sch ? CreateCompatibleDC(sch) : nullptr;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        UINT* px = nullptr;
        HBITMAP bmp = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0) : nullptr;
        if (bmp && px) {
            HGDIOBJ old = SelectObject(mem, bmp);
            if (BitBlt(mem, 0, 0, w, h, sch, orig.x, orig.y, SRCCOPY) && GdiFlush()) {
                pixelSfondo.assign(px, px + size_t(w) * size_t(h));
                for (UINT& p : pixelSfondo) p |= 0xFF000000u;
            }
            SelectObject(mem, old);
            DeleteObject(bmp);
        }
        if (mem) DeleteDC(mem);
        if (sch) ReleaseDC(nullptr, sch);
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
    }

    void aggiornaSfondoSeServe() {
        const int w = std::max(64, clientW), h = std::max(64, clientH);
        if (!sfondoSporco && sfondoW == w && sfondoH == h && bmpSfondo) return;
        sfondoSporco = false;
        sfondoW = w; sfondoH = h;

        bool caricato = false;
        if (indiceSfondo == 0) caricato = caricaJpg(L"sfondi\\colline.jpg", w, h);
        else if (indiceSfondo == 1) caricato = caricaJpg(L"sfondi\\seta.jpg", w, h);
        else if (indiceSfondo == 2) caricato = caricaJpg(L"sfondi\\pastello.jpg", w, h);
        else if (indiceSfondo == 4) { catturaDesktopVero(w, h); caricato = (int(pixelSfondo.size()) == w * h); }
        if (!caricato) generaBancoOttico(w, h);

        bmpSfondo.Reset();
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
        dc->CreateBitmap(D2D1::SizeU(UINT(w), UINT(h)), pixelSfondo.data(), UINT(w * 4), &bp, &bmpSfondo);

        const RECT areaLocale{0, 0, w, h};
        motoreLiquido.impostaSfondoPixel(pixelSfondo.data(), w, h, w * 4, areaLocale);
    }

    void avviaAnimazione(bool versoApertura) {
        manuale = false;
        faseScelta = -1;
        direzioneApri = versoApertura;
        aperto = versoApertura;
        inMoto = true;
        const double p = std::clamp(progresso, 0.0, 1.0);
        const bool dividi = dockSuperaSoglia();
        const double velocita = std::max(0.15, double(velocitaAnim));
        if (versoApertura) {
            const double dur = (dividi ? 0.58 : 0.42) / velocita;
            const double esp = dividi ? 1.85 : 4.0;
            const double x = 1.0 - std::pow(1.0 - p, 1.0 / esp);
            tInizio = oraSecondi() - x * dur;
        } else {
            const double dur = (dividi ? 0.34 : 0.17) / velocita;
            double x = std::sqrt(1.0 - p);
            if (dividi) {
                double lo = 0.0, hi = 1.0;
                for (int i = 0; i < 14; ++i) {
                    const double m = 0.5 * (lo + hi);
                    if (1.0 - m * m * (3.0 - 2.0 * m) > p) lo = m; else hi = m;
                }
                x = 0.5 * (lo + hi);
            }
            tInizio = oraSecondi() - x * dur;
        }
    }

    void saltaAFase(int fase1a6) {
        static const double PUNTI[6] = {0.00, 0.15, 0.34, 0.58, 0.78, 1.00};
        const int idx = std::clamp(fase1a6 - 1, 0, 5);
        manuale = true;
        inMoto = false;
        faseScelta = fase1a6;
        progresso = PUNTI[idx];
        aperto = (progresso > 0.5);
    }

    float calcolaLunghezzaDockPx() const {
        const int n = std::clamp(int(std::lround(numIconeF)), 4, 22);
        const float latoIc = 44.0f * dpi;
        const float gap = 6.0f * dpi;
        const float pad = 10.0f * dpi;
        // n app + App Launcher + separatore + Centro di controllo
        return std::round((n + 2) * latoIc + (n + 1) * gap + 12.0f * dpi + 2.0f * pad);
    }

    bool dockSuperaSoglia() const {
        return calcolaLunghezzaDockPx() > sogliaSplit * dpi;
    }

    void aggiornaTempo() {
        if (!inMoto || manuale) return;
        const double ora = oraSecondi();
        const bool dividi = dockSuperaSoglia();
        const double velocita = std::max(0.15, double(velocitaAnim));
        if (direzioneApri) {
            const double dur = (dividi ? 0.58 : 0.42) / velocita;
            const double x = std::clamp((ora - tInizio) / dur, 0.0, 1.0);
            progresso = 1.0 - std::pow(1.0 - x, dividi ? 1.85 : 4.0);
            if (x >= 1.0) { progresso = 1.0; inMoto = false; }
        } else {
            const double dur = (dividi ? 0.34 : 0.17) / velocita;
            const double x = std::clamp((ora - tInizio) / dur, 0.0, 1.0);
            progresso = dividi ? (1.0 - x * x * (3.0 - 2.0 * x)) : (1.0 - x * x);
            if (x >= 1.0) { progresso = 0.0; inMoto = false; }
        }
    }

    void disegnaIconeSim(const RECT& dockR) {
        const int nTot = std::clamp(int(std::lround(numIconeF)), 4, 22) + 2;
        const bool vert = (latoDock == 3);
        const float pad = 10.0f * dpi;
        const float spanTot = float(vert ? (dockR.bottom - dockR.top) : (dockR.right - dockR.left)) - 2.0f * pad;
        const float passo = spanTot / float(nTot);
        const float latoIc = std::min(42.0f * dpi, passo * 0.84f);

        static const D2D1_COLOR_F tavolozza[] = {
            D2D1::ColorF(0.20f, 0.56f, 0.98f, 0.95f),
            D2D1::ColorF(0.96f, 0.42f, 0.34f, 0.95f),
            D2D1::ColorF(0.18f, 0.78f, 0.52f, 0.95f),
            D2D1::ColorF(0.98f, 0.68f, 0.18f, 0.95f),
            D2D1::ColorF(0.62f, 0.42f, 0.96f, 0.95f),
            D2D1::ColorF(0.16f, 0.72f, 0.86f, 0.95f),
            D2D1::ColorF(0.92f, 0.32f, 0.64f, 0.95f),
        };

        rettIconaCentroSim = {};
        for (int i = 0; i < nTot; ++i) {
            const bool eCentro = (i == nTot - 1);
            float cx = 0, cy = 0;
            if (vert) {
                cx = (dockR.left + dockR.right) * 0.5f;
                cy = dockR.top + pad + (i + 0.5f) * passo;
            } else {
                cx = dockR.left + pad + (i + 0.5f) * passo;
                cy = (dockR.top + dockR.bottom) * 0.5f;
            }
            const D2D1_RECT_F r = {cx - latoIc * 0.5f, cy - latoIc * 0.5f, cx + latoIc * 0.5f, cy + latoIc * 0.5f};
            if (eCentro) {
                rettIconaCentroSim = {LONG(r.left), LONG(r.top), LONG(r.right), LONG(r.bottom)};
                pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.22f) : D2D1::ColorF(0.1f, 0.14f, 0.22f, 0.18f));
                dc->FillRoundedRectangle({r, latoIc * 0.26f, latoIc * 0.26f}, pennello.Get());
                // Simbolo due interruttori in stile Centro di controllo
                pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.95f) : D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.92f));
                const float sw = latoIc * 0.26f, sh = latoIc * 0.105f;
                for (int k = 0; k < 2; ++k) {
                    const float sy = cy + (k ? 4.8f : -4.8f) * dpi;
                    dc->DrawRoundedRectangle({{cx - sw, sy - sh, cx + sw, sy + sh}, sh, sh}, pennello.Get(), 1.5f * dpi);
                    dc->FillEllipse({{cx + (k ? -sw + sh : sw - sh), sy}, sh - 0.8f * dpi, sh - 0.8f * dpi}, pennello.Get());
                }
            } else {
                pennello->SetColor(tavolozza[i % 7]);
                dc->FillRoundedRectangle({r, latoIc * 0.25f, latoIc * 0.25f}, pennello.Get());
                pennello->SetColor(D2D1::ColorF(1, 1, 1, 0.30f));
                dc->DrawRoundedRectangle({{r.left + 1.0f, r.top + 1.0f, r.right - 1.0f, r.bottom - 1.0f},
                                          latoIc * 0.24f, latoIc * 0.24f}, pennello.Get(), 1.0f);
                if (i % 3 == 0 && i > 0) {
                    pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.78f) : D2D1::ColorF(0.1f, 0.12f, 0.18f, 0.75f));
                    if (vert) dc->FillEllipse({{dockR.right - 4.0f * dpi, cy}, 2.2f * dpi, 2.2f * dpi}, pennello.Get());
                    else      dc->FillEllipse({{cx, dockR.bottom - 4.0f * dpi}, 2.2f * dpi, 2.2f * dpi}, pennello.Get());
                }
            }
        }
    }

    void disegnaContenutoCentroSim(const RECT& rCentro, const D2D1_RECT_F& clipBollaSchermo, bool dividi, double k) {
        float op = 0.0f;
        if (dividi) {
            if (k > 0.42 && k < 0.75) {
                const float t4 = float((k - 0.42) / (0.75 - 0.42));
                op = 0.52f * (t4 * t4 * (3.0f - 2.0f * t4));
            } else if (k >= 0.75) {
                const float t5 = float(std::clamp((k - 0.75) / 0.21, 0.0, 1.0));
                op = 0.52f + 0.48f * (t5 * t5 * (3.0f - 2.0f * t5));
            }
        } else {
            const float u = float(std::clamp((k - 0.64) / 0.36, 0.0, 1.0));
            op = u * u * (3.0f - 2.0f * u);
        }
        if (op <= 0.005f) return;

        dc->PushAxisAlignedClip(clipBollaSchermo, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dc->PushLayer(D2D1::LayerParameters1(clipBollaSchermo, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), op), nullptr);

        if (dividi && k < 0.995) {
            const float pw = std::max(1.0f, float(rCentro.right - rCentro.left));
            const float ph = std::max(1.0f, float(rCentro.bottom - rCentro.top));
            const float bw = std::max(1.0f, clipBollaSchermo.right - clipBollaSchermo.left);
            const float bh = std::max(1.0f, clipBollaSchermo.bottom - clipBollaSchermo.top);
            const float sc = std::clamp(std::min(bw / pw, bh / ph), 0.82f, 1.0f);
            const float cxC = (rCentro.left + rCentro.right) * 0.5f;
            const float cyC = (rCentro.top + rCentro.bottom) * 0.5f;
            const float cxB = (clipBollaSchermo.left + clipBollaSchermo.right) * 0.5f;
            const float cyB = (clipBollaSchermo.top + clipBollaSchermo.bottom) * 0.5f;
            dc->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc, {cxC, cyC}) *
                             D2D1::Matrix3x2F::Translation(cxB - cxC, cyB - cyC));
        }

        const float pad = 16.0f * dpi;
        const float L = rCentro.left + pad, R = rCentro.right - pad;
        const float T = rCentro.top + pad;
        const float W = std::max(80.0f, R - L);
        const D2D1_COLOR_F fondoTessera = temaScuro ? D2D1::ColorF(1, 1, 1, 0.11f) : D2D1::ColorF(0.08f, 0.12f, 0.20f, 0.09f);
        const D2D1_COLOR_F ink = temaScuro ? D2D1::ColorF(1, 1, 1, 0.92f) : D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.90f);
        const D2D1_COLOR_F subInk = temaScuro ? D2D1::ColorF(1, 1, 1, 0.58f) : D2D1::ColorF(0.08f, 0.10f, 0.15f, 0.56f);

        // 2x2 tessere rapide (Wi-Fi, Bluetooth, Non disturbare, Tema)
        const float gap = 8.0f * dpi;
        const float tw = (W - gap) * 0.5f;
        const float th = 50.0f * dpi;
        const wchar_t* nomi[4] = {L"Wi-Fi", L"Bluetooth", L"Concentrazione", L"Tema scuro"};
        const wchar_t* stati[4] = {L"Fibra Casa", L"Attivo", L"Spento", temaScuro ? L"Attivo" : L"Chiaro"};
        const bool accesi[4] = {true, true, false, temaScuro};
        for (int i = 0; i < 4; ++i) {
            const float x = L + (i % 2) * (tw + gap);
            const float y = T + (i / 2) * (th + gap);
            const D2D1_RECT_F tr = {x, y, x + tw, y + th};
            pennello->SetColor(accesi[i] ? D2D1::ColorF(0.20f, 0.54f, 0.98f, 0.82f) : fondoTessera);
            dc->FillRoundedRectangle({tr, 13 * dpi, 13 * dpi}, pennello.Get());
            pennello->SetColor(accesi[i] ? D2D1::ColorF(1, 1, 1, 0.96f) : ink);
            dc->DrawText(nomi[i], UINT32(std::wcslen(nomi[i])), fmtNormale.Get(),
                         {x + 12 * dpi, y + 8 * dpi, tr.right - 8 * dpi, y + 26 * dpi}, pennello.Get());
            pennello->SetColor(accesi[i] ? D2D1::ColorF(1, 1, 1, 0.76f) : subInk);
            dc->DrawText(stati[i], UINT32(std::wcslen(stati[i])), fmtPiccolo.Get(),
                         {x + 12 * dpi, y + 26 * dpi, tr.right - 8 * dpi, tr.bottom - 4 * dpi}, pennello.Get());
        }

        // Cursori Volume e Luminosita'
        float yCur = T + 2 * (th + gap) + 8 * dpi;
        const wchar_t* eticCur[2] = {L"Volume", L"Luminosità"};
        const float valCur[2] = {0.72f, 0.84f};
        for (int i = 0; i < 2; ++i) {
            pennello->SetColor(subInk);
            dc->DrawText(eticCur[i], UINT32(std::wcslen(eticCur[i])), fmtPiccolo.Get(),
                         {L + 2 * dpi, yCur, R, yCur + 16 * dpi}, pennello.Get());
            yCur += 18 * dpi;
            const D2D1_RECT_F br = {L, yCur, R, yCur + 28 * dpi};
            pennello->SetColor(fondoTessera);
            dc->FillRoundedRectangle({br, 14 * dpi, 14 * dpi}, pennello.Get());
            const D2D1_RECT_F pieno = {L, yCur, L + W * valCur[i], yCur + 28 * dpi};
            pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.86f) : D2D1::ColorF(0.18f, 0.52f, 0.96f, 0.85f));
            dc->FillRoundedRectangle({pieno, 14 * dpi, 14 * dpi}, pennello.Get());
            yCur += 36 * dpi;
        }

        // Riga scorciatoie rotonde in basso (Notifiche, Widget, Mixer, Appunti, Impostazioni)
        yCur += 6 * dpi;
        const int nSc = 5;
        const float rSc = 18.0f * dpi;
        const float passoSc = W / float(nSc);
        const wchar_t* sigle[5] = {L"N", L"W", L"M", L"A", L"⚙"};
        for (int i = 0; i < nSc; ++i) {
            const float cx = L + (i + 0.5f) * passoSc;
            const float cy = yCur + rSc;
            pennello->SetColor(fondoTessera);
            dc->FillEllipse({{cx, cy}, rSc, rSc}, pennello.Get());
            pennello->SetColor(ink);
            dc->DrawText(sigle[i], UINT32(std::wcslen(sigle[i])), fmtNormale.Get(),
                         {cx - 8 * dpi, cy - 9 * dpi, cx + 10 * dpi, cy + 10 * dpi}, pennello.Get());
        }

        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->PopLayer();
        dc->PopAxisAlignedClip();
    }

    void disegnaPannelloControlloLab() {
        bottoni.clear();
        const float pad = 14.0f * dpi;
        const float x0 = 16.0f * dpi, y0 = 16.0f * dpi;
        const float pw = std::min(392.0f * dpi, clientW * 0.42f);
        const float x1 = x0 + pw;

        const D2D1_COLOR_F bgCard = temaScuro ? D2D1::ColorF(0.07f, 0.08f, 0.12f, 0.88f)
                                              : D2D1::ColorF(0.97f, 0.98f, 1.0f, 0.92f);
        const D2D1_COLOR_F ink = temaScuro ? D2D1::ColorF(1, 1, 1, 0.94f) : D2D1::ColorF(0.08f, 0.10f, 0.16f, 0.92f);
        const D2D1_COLOR_F sub = temaScuro ? D2D1::ColorF(1, 1, 1, 0.62f) : D2D1::ColorF(0.12f, 0.16f, 0.24f, 0.65f);

        const float hStimata = std::min(float(clientH) - 32.0f * dpi, 840.0f * dpi);
        pennello->SetColor(bgCard);
        dc->FillRoundedRectangle({{x0, y0, x1, y0 + hStimata}, 18 * dpi, 18 * dpi}, pennello.Get());
        pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.10f));
        dc->DrawRoundedRectangle({{x0, y0, x1, y0 + hStimata}, 18 * dpi, 18 * dpi}, pennello.Get(), 1.0f * dpi);

        float y = y0 + pad;
        const float L = x0 + pad, R = x1 - pad, W = R - L;

        pennello->SetColor(ink);
        const wchar_t* tit = L"Laboratorio Liquid Glass & Divisione";
        dc->DrawText(tit, UINT32(std::wcslen(tit)), fmtTitolo.Get(), {L, y, R, y + 24 * dpi}, pennello.Get());
        y += 24 * dpi;

        // Badge stato soglia dal vivo!
        const bool dividi = dockSuperaSoglia();
        const int dockPx100 = int(std::lround(calcolaLunghezzaDockPx() / dpi));
        const int soglia100 = int(std::lround(sogliaSplit));
        wchar_t infoSoglia[160]{};
        std::swprintf(infoSoglia, 160,
                      dividi ? L"DOCK LUNGO (%d px > %d px)  •  DIVISIONE A GOCCIA (6 fasi)"
                             : L"DOCK CORTO (%d px <= %d px)  •  ESPANSIONE UNITA",
                      dockPx100, soglia100);
        const D2D1_RECT_F rBadge = {L, y, R, y + 26 * dpi};
        pennello->SetColor(dividi ? D2D1::ColorF(0.14f, 0.62f, 0.44f, 0.32f) : D2D1::ColorF(0.22f, 0.48f, 0.92f, 0.28f));
        dc->FillRoundedRectangle({rBadge, 8 * dpi, 8 * dpi}, pennello.Get());
        pennello->SetColor(dividi ? D2D1::ColorF(0.38f, 0.96f, 0.72f, 1.0f) : D2D1::ColorF(0.55f, 0.80f, 1.0f, 1.0f));
        if (!temaScuro) pennello->SetColor(dividi ? D2D1::ColorF(0.05f, 0.45f, 0.28f, 1.0f) : D2D1::ColorF(0.10f, 0.34f, 0.78f, 1.0f));
        dc->DrawText(infoSoglia, UINT32(std::wcslen(infoSoglia)), fmtBadge.Get(),
                     {L + 8 * dpi, y + 5 * dpi, R - 6 * dpi, y + 24 * dpi}, pennello.Get());
        y += 32 * dpi;

        auto aggBottone = [&](int id, const wchar_t* t, D2D1_RECT_F r, bool att = false, bool acc = false) {
            bottoni.push_back({id, t, r, att, acc});
            const bool sopra = (mouseX >= r.left && mouseX <= r.right && mouseY >= r.top && mouseY <= r.bottom);
            if (acc) pennello->SetColor(D2D1::ColorF(0.20f, 0.54f, 0.98f, sopra ? 0.98f : 0.88f));
            else if (att) pennello->SetColor(D2D1::ColorF(0.24f, 0.68f, 0.56f, 0.85f));
            else pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, sopra ? 0.18f : 0.10f)
                                              : D2D1::ColorF(0.08f, 0.12f, 0.20f, sopra ? 0.14f : 0.08f));
            dc->FillRoundedRectangle({r, 8 * dpi, 8 * dpi}, pennello.Get());
            pennello->SetColor((acc || att) ? D2D1::ColorF(1, 1, 1, 0.98f) : ink);
            dc->DrawText(t, UINT32(std::wcslen(t)), fmtPiccolo.Get(),
                         {r.left + 6 * dpi, r.top + 5 * dpi, r.right - 4 * dpi, r.bottom - 2 * dpi}, pennello.Get());
        };

        // Riga azione principale
        const float wApri = W * 0.64f;
        aggBottone(100, (progresso > 0.5) ? L"Chiudi Centro  [Spazio]" : L"Apri Centro  [Spazio]",
                   {L, y, L + wApri, y + 28 * dpi}, false, true);
        aggBottone(101, latoDock == 0 ? L"Lato: Basso" : L"Lato: Destra",
                   {L + wApri + 6 * dpi, y, R, y + 28 * dpi}, false, false);
        y += 34 * dpi;

        // Pulsanti rapidi per i 6 passaggi del disegno dell'utente!
        const wchar_t* eticFasi[6] = {L"① Base", L"② Sale", L"③ Spalle", L"④ Cless.", L"⑤ Goccia", L"⑥ Sep."};
        const float wf = (W - 5 * 4 * dpi) / 6.0f;
        for (int i = 0; i < 6; ++i) {
            const float bx = L + i * (wf + 4 * dpi);
            aggBottone(201 + i, eticFasi[i], {bx, y, bx + wf, y + 25 * dpi}, manuale && faseScelta == (i + 1), false);
        }
        y += 30 * dpi;

        // Scrubber manuale progresso 0..100%
        wchar_t bufProg[96]{};
        const int numFaseAtt = (progresso <= 0.01) ? 1 : (progresso < 0.20) ? 2 : (progresso < 0.42) ? 3
                             : (progresso < 0.75) ? 4 : (progresso < 0.89) ? 5 : 6;
        std::swprintf(bufProg, 96, L"Scrubber fotogramma: %d%%  (Passaggio %d/6%ls)",
                      int(std::lround(progresso * 100.0)), numFaseAtt, manuale ? L" • fermo" : L"");
        pennello->SetColor(sub);
        dc->DrawText(bufProg, UINT32(std::wcslen(bufProg)), fmtPiccolo.Get(), {L, y, R, y + 16 * dpi}, pennello.Get());
        y += 17 * dpi;
        barraProgresso = {L, y, R, y + 12 * dpi};
        pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.14f) : D2D1::ColorF(0, 0, 0, 0.12f));
        dc->FillRoundedRectangle({barraProgresso, 6 * dpi, 6 * dpi}, pennello.Get());
        pennello->SetColor(D2D1::ColorF(0.24f, 0.68f, 0.98f, 0.92f));
        dc->FillRoundedRectangle({{L, y, L + W * float(progresso), y + 12 * dpi}, 6 * dpi, 6 * dpi}, pennello.Get());
        y += 18 * dpi;

        // Sfondi + Tema
        const wchar_t* nomiSf[5] = {L"Colline", L"Seta", L"Pastello", L"Griglia", L"Desktop"};
        const float ws = (W - 4 * 4 * dpi) / 5.0f;
        for (int i = 0; i < 5; ++i) {
            const float bx = L + i * (ws + 4 * dpi);
            aggBottone(300 + i, nomiSf[i], {bx, y, bx + ws, y + 24 * dpi}, indiceSfondo == i, false);
        }
        y += 30 * dpi;

        // Cursori taratura
        for (size_t i = 0; i < cursori.size(); ++i) {
            Cursore& c = cursori[i];
            wchar_t valTxt[64]{};
            if (c.decimali == 0) std::swprintf(valTxt, 64, L"%d%ls", int(std::lround(*c.valore)), c.unita);
            else if (c.decimali == 2) std::swprintf(valTxt, 64, L"%.2f%ls", *c.valore, c.unita);
            else std::swprintf(valTxt, 64, L"%.3f%ls", *c.valore, c.unita);

            pennello->SetColor(ink);
            dc->DrawText(c.etichetta, UINT32(std::wcslen(c.etichetta)), fmtPiccolo.Get(), {L, y, L + W * 0.68f, y + 15 * dpi}, pennello.Get());
            pennello->SetColor(sub);
            dc->DrawText(valTxt, UINT32(std::wcslen(valTxt)), fmtPiccolo.Get(), {R - 72 * dpi, y, R, y + 15 * dpi}, pennello.Get());
            y += 15 * dpi;

            c.barra = {L, y, R, y + 8 * dpi};
            pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.13f) : D2D1::ColorF(0, 0, 0, 0.12f));
            dc->FillRoundedRectangle({c.barra, 4 * dpi, 4 * dpi}, pennello.Get());
            const float fraz = std::clamp((*c.valore - c.minimo) / (c.massimo - c.minimo), 0.0f, 1.0f);
            pennello->SetColor(D2D1::ColorF(0.28f, 0.62f, 0.98f, 0.90f));
            dc->FillRoundedRectangle({{L, y, L + W * fraz, y + 8 * dpi}, 4 * dpi, 4 * dpi}, pennello.Get());
            pennello->SetColor(D2D1::ColorF(1, 1, 1, 0.96f));
            dc->FillEllipse({{L + W * fraz, y + 4 * dpi}, 5.5f * dpi, 5.5f * dpi}, pennello.Get());
            y += 13 * dpi;
        }

        y += 6 * dpi;
        const float wMet = (W - 8 * dpi) * 0.5f;
        aggBottone(400, L"Salva per FluidWin", {L, y, L + wMet + 18 * dpi, y + 28 * dpi}, false, true);
        aggBottone(401, temaScuro ? L"Tema: Scuro" : L"Tema: Chiaro",
                   {L + wMet + 24 * dpi, y, L + W - 58 * dpi, y + 28 * dpi}, false, false);
        aggBottone(402, L"Reset", {R - 52 * dpi, y, R, y + 28 * dpi}, false, false);
        y += 32 * dpi;

        if (oraSecondi() - tMessaggioSalvataggio < 3.5 && !testoSalvataggio.empty()) {
            pennello->SetColor(D2D1::ColorF(0.36f, 0.94f, 0.66f, 0.98f));
            dc->DrawText(testoSalvataggio.c_str(), UINT32(testoSalvataggio.size()), fmtPiccolo.Get(),
                         {L, y, R, y + 18 * dpi}, pennello.Get());
        }
    }

    void renderizza() {
        if (!dc || !targetD2D) return;
        aggiornaTempo();
        aggiornaSfondoSeServe();

        // Calcolo geometria del Dock e del Centro simulati nella parte libera a destra del pannello comandi
        const float xPannelloFine = std::min(392.0f * dpi, clientW * 0.42f) + 28.0f * dpi;
        const float areaLiberaCx = (xPannelloFine + float(clientW)) * 0.5f;
        const float spanDock = calcolaLunghezzaDockPx();
        const float spessDock = std::round(60.0f * dpi);
        const bool dividi = dockSuperaSoglia();

        RECT dockR{}, centroR{};
        if (latoDock == 0) {
            // Dock orizzontale in basso
            const LONG dB = clientH - LONG(std::lround(26.0f * dpi));
            const LONG dT = dB - LONG(spessDock);
            const LONG maxSpan = LONG(clientW - xPannelloFine - 32.0f * dpi);
            const LONG wEff = std::min(LONG(spanDock), std::max(220L, maxSpan));
            const LONG dL = LONG(std::lround(areaLiberaCx)) - wEff / 2;
            dockR = {dL, dT, dL + wEff, dB};

            const LONG cW = dividi ? LONG(std::lround(larghezzaCentro * dpi))
                                   : std::max(wEff, LONG(std::lround(336.0f * dpi)));
            const LONG cH = LONG(std::lround(396.0f * dpi));
            const LONG stacco = dividi ? LONG(std::lround(staccoCentro * dpi)) : LONG(std::lround(18.0f * dpi));
            const LONG cB = dT - stacco;
            const LONG cL = (dockR.left + dockR.right - cW) / 2;
            centroR = {cL, cB - cH, cL + cW, cB};
        } else {
            // Dock verticale a destra
            const LONG dR = clientW - LONG(std::lround(24.0f * dpi));
            const LONG dL = dR - LONG(spessDock);
            const LONG maxSpan = LONG(clientH - 64.0f * dpi);
            const LONG hEff = std::min(LONG(spanDock), std::max(220L, maxSpan));
            const LONG dT = clientH / 2 - hEff / 2;
            dockR = {dL, dT, dR, dT + hEff};

            const LONG cW = LONG(std::lround((dividi ? larghezzaCentro : 336.0f) * dpi));
            const LONG cH = dividi ? LONG(std::lround(396.0f * dpi))
                                   : std::max(hEff, LONG(std::lround(396.0f * dpi)));
            const LONG stacco = dividi ? LONG(std::lround(staccoCentro * dpi)) : LONG(std::lround(18.0f * dpi));
            const LONG cR = dL - stacco;
            const LONG cT = (dockR.top + dockR.bottom - cH) / 2;
            centroR = {cR - cW, cT, cR, cT + cH};
        }
        rettDockSim = dockR;

        RECT ingombro{};
        UnionRect(&ingombro, &dockR, &centroR);
        const LONG margine = LONG(std::lround(32.0f * dpi));
        InflateRect(&ingombro, margine, margine);
        RECT schermoClient{0, 0, clientW, clientH};
        IntersectRect(&ingombro, &ingombro, &schermoClient);

        const int sw = std::max(16, int(ingombro.right - ingombro.left));
        const int sh = std::max(16, int(ingombro.bottom - ingombro.top));

        bool ricreate = false;
        vetroliquido::CostantiGpu costanti{};
        bool lentePronta = false;
        if (motoreLiquido.assicuraSuperfici(sw, sh, ricreate) && assicuraCopiaLente(sw, sh)) {
            RECT dLoc = dockR, cLoc = centroR;
            OffsetRect(&dLoc, -ingombro.left, -ingombro.top);
            OffsetRect(&cLoc, -ingombro.left, -ingombro.top);

            vetroliquido::Scena scena{};
            scena.larghezza = sw;
            scena.altezza = sh;
            scena.dpi = dpi;
            scena.lato = latoDock;
            scena.dividi = dividi;
            scena.progresso = float(progresso);
            scena.dock = dLoc;
            scena.centro = cLoc;
            scena.raggioDock = 18.0f * dpi;
            scena.raggioCentro = 22.0f * dpi;
            scena.tinta = temaScuro ? D2D1::ColorF(0.11f, 0.12f, 0.15f, 1.0f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f);
            scena.opacitaTinta = opacitaTinta / 100.0f;
            scena.luceBordo = luceBordo / 100.0f;
            scena.sfocatura = sfocatura;
            scena.soloShader = true;   // nel banco di prova lo shader renderizza sia i bordi rifrattivi sia l'interno sfocato!
            scena.ottica = ottica;

            if (motoreLiquido.disegna(scena, {ingombro.left, ingombro.top}, &costanti, texLenteCopia.Get())) {
                lentePronta = true;
            }
        }

        dc->SetTarget(targetD2D.Get());
        dc->BeginDraw();
        if (bmpSfondo) {
            dc->DrawBitmap(bmpSfondo.Get(), D2D1::RectF(0, 0, float(clientW), float(clientH)));
        } else {
            dc->Clear(D2D1::ColorF(0.08f, 0.10f, 0.15f, 1.0f));
        }

        if (lentePronta && bmpLenteCopia) {
            dc->DrawBitmap(bmpLenteCopia.Get(),
                           D2D1::RectF(float(ingombro.left), float(ingombro.top), float(ingombro.right), float(ingombro.bottom)),
                           1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                           D2D1::RectF(0, 0, float(sw), float(sh)));
        }

        // Icone del dock sopra il vetro inferiore
        disegnaIconeSim(dockR);

        // Contenuto del Centro di controllo sopra la bolla superiore (con la stessa curva di opacita' e clip!)
        if (progresso > 0.01) {
            const D2D1_RECT_F bLoc = vetroliquido::rettangoloBolla(costanti);
            const D2D1_RECT_F bSchermo = {
                bLoc.left + ingombro.left + 2.0f * dpi,
                bLoc.top + ingombro.top + 2.0f * dpi,
                bLoc.right + ingombro.left - 2.0f * dpi,
                bLoc.bottom + ingombro.top - 2.0f * dpi
            };
            disegnaContenutoCentroSim(centroR, bSchermo, dividi, progresso);
        }

        // Linea tratteggiata discreta della soglia sopra il dock per capire visivamente dove scatta la divisione!
        if (latoDock == 0) {
            const float metaSoglia = sogliaSplit * dpi * 0.5f;
            const float cxDock = (dockR.left + dockR.right) * 0.5f;
            const float yInd = float(dockR.bottom) + 9.0f * dpi;
            pennello->SetColor(temaScuro ? D2D1::ColorF(1, 1, 1, 0.32f) : D2D1::ColorF(0.08f, 0.12f, 0.22f, 0.36f));
            dc->DrawLine({cxDock - metaSoglia, yInd}, {cxDock + metaSoglia, yInd}, pennello.Get(), 1.5f * dpi);
            dc->DrawLine({cxDock - metaSoglia, yInd - 4 * dpi}, {cxDock - metaSoglia, yInd + 4 * dpi}, pennello.Get(), 1.5f * dpi);
            dc->DrawLine({cxDock + metaSoglia, yInd - 4 * dpi}, {cxDock + metaSoglia, yInd + 4 * dpi}, pennello.Get(), 1.5f * dpi);
        }

        disegnaPannelloControlloLab();
        dc->EndDraw();
        swapChain->Present(1, 0);
    }

    void aggiornaCursoreDaMouse(int idx, float mx) {
        if (idx < 0 || idx >= int(cursori.size())) return;
        Cursore& c = cursori[size_t(idx)];
        const float fraz = std::clamp((mx - c.barra.left) / std::max(1.0f, c.barra.right - c.barra.left), 0.0f, 1.0f);
        float nuovo = c.minimo + (c.massimo - c.minimo) * fraz;
        if (c.decimali == 0) nuovo = std::round(nuovo);
        *c.valore = nuovo;
    }

    void gestisciBottone(int id) {
        if (id == 100) {
            avviaAnimazione(progresso < 0.5);
        } else if (id == 101) {
            latoDock = (latoDock == 0) ? 3 : 0;
        } else if (id >= 201 && id <= 206) {
            saltaAFase(id - 200);
        } else if (id >= 300 && id <= 304) {
            indiceSfondo = id - 300;
            sfondoSporco = true;
        } else if (id == 400) {
            salvaSuRegistro();
        } else if (id == 401) {
            temaScuro = !temaScuro;
            BOOL dark = temaScuro ? TRUE : FALSE;
            DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
            if (indiceSfondo == 3) sfondoSporco = true;
        } else if (id == 402) {
            impostaPredefiniti();
        }
    }

    void suMouseGiu(float mx, float my) {
        for (const auto& b : bottoni) {
            if (mx >= b.r.left && mx <= b.r.right && my >= b.r.top && my <= b.r.bottom) {
                gestisciBottone(b.id);
                return;
            }
        }
        if (mx >= barraProgresso.left && mx <= barraProgresso.right &&
            my >= barraProgresso.top - 6 * dpi && my <= barraProgresso.bottom + 6 * dpi) {
            trascinaProgresso = true;
            manuale = true;
            inMoto = false;
            faseScelta = -1;
            progresso = std::clamp((mx - barraProgresso.left) / std::max(1.0f, barraProgresso.right - barraProgresso.left), 0.0f, 1.0f);
            SetCapture(hwnd);
            return;
        }
        for (size_t i = 0; i < cursori.size(); ++i) {
            const auto& r = cursori[i].barra;
            if (mx >= r.left - 6 * dpi && mx <= r.right + 6 * dpi &&
                my >= r.top - 8 * dpi && my <= r.bottom + 8 * dpi) {
                cursoreAttivo = int(i);
                aggiornaCursoreDaMouse(cursoreAttivo, mx);
                SetCapture(hwnd);
                return;
            }
        }
        // Clic sull'icona del Centro di controllo o sul dock simulato!
        if (mx >= rettDockSim.left && mx <= rettDockSim.right &&
            my >= rettDockSim.top && my <= rettDockSim.bottom) {
            avviaAnimazione(progresso < 0.5);
        }
    }

    void suMouseMossa(float mx, float my) {
        mouseX = mx; mouseY = my;
        if (trascinaProgresso) {
            progresso = std::clamp((mx - barraProgresso.left) / std::max(1.0f, barraProgresso.right - barraProgresso.left), 0.0f, 1.0f);
        } else if (cursoreAttivo >= 0) {
            aggiornaCursoreDaMouse(cursoreAttivo, mx);
        }
    }

    void suMouseSu() {
        if (trascinaProgresso || cursoreAttivo >= 0) {
            trascinaProgresso = false;
            cursoreAttivo = -1;
            ReleaseCapture();
        }
    }
};

AppLab* gLab = nullptr;

LRESULT CALLBACK procLab(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (!gLab) return DefWindowProcW(h, m, w, l);
    switch (m) {
        case WM_SIZE:
            if (w != SIZE_MINIMIZED) {
                const int nw = LOWORD(l), nh = HIWORD(l);
                if (nw > 32 && nh > 32 && (nw != gLab->clientW || nh != gLab->clientH)) {
                    gLab->clientW = nw;
                    gLab->clientH = nh;
                    gLab->ricreaBersaglioFinestra();
                }
            }
            return 0;
        case WM_DPICHANGED: {
            gLab->dpi = HIWORD(w) / 96.0f;
            gLab->ricreaFont();
            const RECT* nr = reinterpret_cast<const RECT*>(l);
            SetWindowPos(h, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_LBUTTONDOWN:
            gLab->suMouseGiu(float(GET_X_LPARAM(l)), float(GET_Y_LPARAM(l)));
            return 0;
        case WM_MOUSEMOVE:
            gLab->suMouseMossa(float(GET_X_LPARAM(l)), float(GET_Y_LPARAM(l)));
            return 0;
        case WM_LBUTTONUP:
            gLab->suMouseSu();
            return 0;
        case WM_KEYDOWN:
            if (w == VK_SPACE) gLab->avviaAnimazione(gLab->progresso < 0.5);
            else if (w >= '1' && w <= '6') gLab->saltaAFase(int(w - '0'));
            else if (w == VK_ESCAPE) PostQuitMessage(0);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

} // namespace

static bool salvaBitmapPng(IWICImagingFactory* wic, const wchar_t* percorso, int w, int h, const UINT* pixelBgra) {
    if (!wic || !percorso || !pixelBgra || w < 2 || h < 2) return false;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(percorso, GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(UINT(w), UINT(h)))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) ||
        FAILED(frame->WritePixels(UINT(h), UINT(w * 4), UINT(size_t(w) * size_t(h) * 4),
                                  const_cast<BYTE*>(reinterpret_cast<const BYTE*>(pixelBgra)))) ||
        FAILED(frame->Commit()) ||
        FAILED(enc->Commit())) return false;
    return true;
}

static int eseguiEsportazioneHeadless(HINSTANCE inst, const wchar_t* percorsoOut) {
    // Renderizza sulla GPU vera (senza mai mostrare finestre a schermo!) una tavola 2x3 coi 6 passaggi del disegno!
    AppLab app;
    gLab = &app;
    app.impostaPredefiniti();
    app.dpi = 1.0f;
    app.numIconeF = 13.0f;   // dock lungo (~726 px > 520 px)
    app.clientW = 920;
    app.clientH = 560;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = inst;
    wc.lpszClassName = L"FluidWin.LabOffscreen";
    RegisterClassExW(&wc);
    app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, app.clientW, app.clientH,
                               nullptr, nullptr, inst, nullptr);
    if (!app.hwnd || !app.inizializzaGrafica()) return 2;

    const int cellW = 760, cellH = 540;
    app.clientW = cellW;
    app.clientH = cellH;
    app.ricreaBersaglioFinestra();
    app.indiceSfondo = 3;   // Banco ottico con griglia e card per esaltare la rifrazione di Snell
    app.sfondoSporco = true;
    app.aggiornaSfondoSeServe();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = UINT(cellW); td.Height = UINT(cellH);
    td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(app.dev->CreateTexture2D(&td, nullptr, &staging))) return 3;

    // Modalita' diagnostica:
    // - "zoom75": 6 fotogrammi ravvicinati su post-stacco (75.2% -> 76.5% -> 78.0% -> 82.0% -> 88.0% -> 95.0%) per vedere lo stendersi orizzontale!
    // - "otto8":  8 fotogrammi (4x2) corrispondenti agli 8 disegni dei lati viscosi (36% -> 46% -> 58% -> 71% -> 75.5% -> 81% -> 89% -> 100%)!
    const bool zoomStacco = (std::wcsstr(percorsoOut, L"zoom75") != nullptr);
    const bool ottoPassi  = (std::wcsstr(percorsoOut, L"otto8") != nullptr);
    const int nCelle = ottoPassi ? 8 : 6;
    const int nRighe = ottoPassi ? 4 : 3;
    const int totWReal = cellW * 2, totHReal = cellH * nRighe;
    std::vector<UINT> tavola(size_t(totWReal) * size_t(totHReal), 0xFF101420u);

    static const double FASI_NORM[6] = {0.00, 0.15, 0.34, 0.58, 0.78, 1.00};
    static const double FASI_ZOOM[6] = {0.752, 0.768, 0.785, 0.825, 0.880, 0.955};
    static const double FASI_OTTO[8] = {0.36, 0.46, 0.57, 0.70, 0.755, 0.815, 0.895, 1.00};
    static const wchar_t* TITOLI_NORM[6] = {
        L"① Stato normale del dock (p = 0%)",
        L"② Il dock inizia ad allungarsi verso l'alto (p = 15%)",
        L"③ Spalle piegate gelatinose, Centro non ancora visibile (p = 34%)",
        L"④ Lati viscosi e clessidra, il Centro inizia a vedersi (p = 58%)",
        L"⑤ Stacco e gocce che iniziano a stendersi (p = 78%)",
        L"⑥ Due finestre Liquid Glass separate e riposate (p = 100%)"
    };
    static const wchar_t* TITOLI_ZOOM[6] = {
        L"p = 75.2% • Appena staccato (lati ancora inclinati)",
        L"p = 76.8% • Entrambe le gocce si muovono subito",
        L"p = 78.5% • Iniziano ad allargarsi in orizzontale",
        L"p = 82.5% • Le gocce si spalmano lungo i bordi",
        L"p = 88.0% • Onda larga distesa (puntina residua)",
        L"p = 95.5% • Quasi completamente spianate"
    };
    static const wchar_t* TITOLI_OTTO[8] = {
        L"① (36%) • Tutta la larghezza scende nel collo",
        L"② (46%) • I lati si stringono pendendo verso il centro",
        L"③ (57%) • Riduzione continua dei lati viscosi",
        L"④ (70%) • Filo stretto ma tutti i lati tirati giù",
        L"⑤ (75.5%) • Distacco morbido del filo centrale",
        L"⑥ (81.5%) • Le due gocce si allargano sui bordi",
        L"⑦ (89.5%) • Gocce stese in orizzontale (lieve punta)",
        L"⑧ (100%) • Bordi completamente distesi e piatti"
    };

    for (int f = 0; f < nCelle; ++f) {
        const double pQui = ottoPassi ? FASI_OTTO[f] : (zoomStacco ? FASI_ZOOM[f] : FASI_NORM[f]);
        const wchar_t* titQui = ottoPassi ? TITOLI_OTTO[f] : (zoomStacco ? TITOLI_ZOOM[f] : TITOLI_NORM[f]);
        const LONG dW = 626, dH = 60;
        const LONG dL = (cellW - dW) / 2, dB = cellH - 26, dT = dB - dH;
        const RECT dockR{dL, dT, dL + dW, dB};
        const LONG cW = 356, cH = 368, stacco = 52;
        const LONG cB = dT - stacco, cL = (cellW - cW) / 2;
        const RECT centroR{cL, cB - cH, cL + cW, cB};

        bool ric = false;
        app.motoreLiquido.assicuraSuperfici(cellW, cellH, ric);
        app.assicuraCopiaLente(cellW, cellH);

        vetroliquido::Scena scena{};
        scena.larghezza = cellW;
        scena.altezza = cellH;
        scena.dpi = 1.0f;
        scena.lato = 0;
        scena.dividi = true;
        scena.progresso = float(pQui);
        scena.dock = dockR;
        scena.centro = centroR;
        scena.raggioDock = 18.0f;
        scena.raggioCentro = 22.0f;
        scena.tinta = D2D1::ColorF(0.11f, 0.12f, 0.15f, 1.0f);
        scena.opacitaTinta = 0.28f;
        scena.luceBordo = 0.65f;
        scena.sfocatura = 18.0f;
        scena.soloShader = true;
        scena.ottica = app.ottica;

        vetroliquido::CostantiGpu cost{};
        app.motoreLiquido.disegna(scena, {0, 0}, &cost, app.texLenteCopia.Get());

        app.dc->SetTarget(app.targetD2D.Get());
        app.dc->BeginDraw();
        if (zoomStacco) {
            // Inquadratura 2.0x sull'intera larghezza inferiore del Centro e sul tetto del Dock per vedere lo stendersi orizzontale!
            const D2D1_POINT_2F centroZoom{float(cellW) * 0.5f, float(dT - 24)};
            app.dc->SetTransform(D2D1::Matrix3x2F::Scale(2.0f, 2.0f, centroZoom) *
                                 D2D1::Matrix3x2F::Translation(0.0f, -90.0f));
        } else if (ottoPassi) {
            const D2D1_POINT_2F centroZoom{float(cellW) * 0.5f, float(dT - 28)};
            app.dc->SetTransform(D2D1::Matrix3x2F::Scale(1.45f, 1.45f, centroZoom) *
                                 D2D1::Matrix3x2F::Translation(0.0f, -40.0f));
        }
        app.dc->DrawBitmap(app.bmpSfondo.Get(), D2D1::RectF(0, 0, float(cellW), float(cellH)));
        app.dc->DrawBitmap(app.bmpLenteCopia.Get(), D2D1::RectF(0, 0, float(cellW), float(cellH)),
                           1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, D2D1::RectF(0, 0, float(cellW), float(cellH)));
        app.disegnaIconeSim(dockR);
        if (pQui > 0.01 && !zoomStacco && !ottoPassi) {
            const D2D1_RECT_F b = vetroliquido::rettangoloBolla(cost);
            app.disegnaContenutoCentroSim(centroR, {b.left + 2, b.top + 2, b.right - 2, b.bottom - 2}, true, pQui);
        }
        app.dc->SetTransform(D2D1::Matrix3x2F::Identity());
        // Etichetta in alto della cella
        app.pennello->SetColor(D2D1::ColorF(0.05f, 0.07f, 0.11f, 0.86f));
        app.dc->FillRoundedRectangle({{14, 12, float(cellW - 14), 44}, 10, 10}, app.pennello.Get());
        app.pennello->SetColor(D2D1::ColorF(1, 1, 1, 0.96f));
        app.dc->DrawText(titQui, UINT32(std::wcslen(titQui)), app.fmtTitolo.Get(),
                         {26, 17, float(cellW - 20), 42}, app.pennello.Get());
        app.dc->EndDraw();

        ComPtr<ID3D11Texture2D> back;
        if (SUCCEEDED(app.swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(back.GetAddressOf())))) {
            app.ctx->CopyResource(staging.Get(), back.Get());
            D3D11_MAPPED_SUBRESOURCE map{};
            if (SUCCEEDED(app.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
                const int colIdx = f % 2, rowIdx = f / 2;
                for (int y = 0; y < cellH; ++y) {
                    UINT* dst = &tavola[size_t(rowIdx * cellH + y) * size_t(totWReal) + size_t(colIdx * cellW)];
                    const BYTE* src = static_cast<const BYTE*>(map.pData) + size_t(y) * map.RowPitch;
                    std::memcpy(dst, src, size_t(cellW) * 4);
                    for (int x = 0; x < cellW; ++x) dst[x] |= 0xFF000000u;
                }
                app.ctx->Unmap(staging.Get(), 0);
            }
        }
    }

    const bool ok = salvaBitmapPng(app.wic.Get(), percorsoOut, totWReal, totHReal, tavola.data());
    app.motoreLiquido.chiudi();
    DestroyWindow(app.hwnd);
    gLab = nullptr;
    return ok ? 0 : 4;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int mostra) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i + 1 < argc; ++i) {
            if (std::wcscmp(argv[i], L"--esporta-anteprima") == 0) {
                const std::wstring out = argv[i + 1];
                LocalFree(argv);
                const int rc = eseguiEsportazioneHeadless(inst, out.c_str());
                CoUninitialize();
                return rc;
            }
        }
        LocalFree(argv);
    }

    AppLab app;
    gLab = &app;
    app.impostaPredefiniti();
    app.leggiDaRegistro();
    app.collegaCursori();

    HDC sch = GetDC(nullptr);
    if (sch) {
        app.dpi = GetDeviceCaps(sch, LOGPIXELSX) / 96.0f;
        ReleaseDC(nullptr, sch);
    }
    app.clientW = int(std::lround(1380.0f * app.dpi));
    app.clientH = int(std::lround(860.0f * app.dpi));

    const int monW = GetSystemMetrics(SM_CXSCREEN);
    const int monH = GetSystemMetrics(SM_CYSCREEN);
    app.clientW = std::min(app.clientW, monW - 80);
    app.clientH = std::min(app.clientH, monH - 100);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = procLab;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"FluidWin.LaboratorioVetro";
    RegisterClassExW(&wc);

    RECT wr{0, 0, app.clientW, app.clientH};
    AdjustWindowRectEx(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0);
    const int winW = wr.right - wr.left, winH = wr.bottom - wr.top;
    app.hwnd = CreateWindowExW(
        0, wc.lpszClassName,
        L"FluidWin — Laboratorio Liquid Glass & Divisione a Goccia (Spazio: Apri/Chiudi | Tasti 1-6: Passaggi)",
        WS_OVERLAPPEDWINDOW,
        std::max(16, (monW - winW) / 2), std::max(16, (monH - winH) / 2),
        winW, winH, nullptr, nullptr, inst, nullptr);
    if (!app.hwnd) return 1;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(app.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    RECT cr{};
    GetClientRect(app.hwnd, &cr);
    app.clientW = std::max(64, int(cr.right - cr.left));
    app.clientH = std::max(64, int(cr.bottom - cr.top));

    if (!app.inizializzaGrafica()) {
        MessageBoxW(app.hwnd, L"Impossibile inizializzare Direct3D 11 / Direct2D.", L"LaboratorioVetro", MB_ICONERROR);
        return 1;
    }

    ShowWindow(app.hwnd, mostra);
    UpdateWindow(app.hwnd);

    MSG msg{};
    bool attivo = true;
    while (attivo) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { attivo = false; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!attivo) break;
        if (!IsIconic(app.hwnd)) app.renderizza();
        else Sleep(16);
    }

    app.motoreLiquido.chiudi();
    gLab = nullptr;
    CoUninitialize();
    return 0;
}
