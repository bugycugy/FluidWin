// Il motore Direct3D condiviso: una sola "device" per dock (con i suoi pannelli e il launcher), genio, gelatina e
// contenuto vivo. Ogni device avvia ~20 thread del driver video e la sua memoria: prima dock e genio ne avevano una a
// testa. Tutti la usano dal thread principale; il contenuto vivo (Windows.Graphics.Capture) anche dai suoi thread,
// per questo e' protetta per l'uso da piu' thread (ID3D10Multithread). L'onda della ricerca resta a parte: disegna in
// un thread suo mentre Direct2D del dock disegna su questa, e i due si pesterebbero lo stato della pipeline.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi1_3.h>
#ifdef FLUIDWIN_D3D_DEBUG
#include <cstdio>
#include <map>
#include <string>
#include <vector>
#endif

namespace gpu {

struct Condivisa { ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; };

// Creata alla prima richiesta; mai liberata (vive quanto FluidWin; se la GPU si perde FluidWin si riavvia da capo)
inline const Condivisa& condivisa() {
    static Condivisa g = [] {
        Condivisa c;
        D3D_FEATURE_LEVEL fl;
#ifdef FLUIDWIN_D3D_DEBUG
        // (solo build di debug: livello di debug di D3D11, serve la funzione "Strumenti grafici" di Windows; senza, si va avanti normali)
        if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_DEBUG,
                                        nullptr, 0, D3D11_SDK_VERSION, &c.dev, &fl, &c.ctx))) {
            ID3D11InfoQueue* q = nullptr;
            if (SUCCEEDED(c.dev->QueryInterface(__uuidof(ID3D11InfoQueue), (void**)&q))) { q->SetMessageCountLimit(4096); q->Release(); }
        } else
#endif
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &c.dev, &fl, &c.ctx))) return Condivisa{};
        // latenza minima: un solo fotogramma in coda (come facevano dock e genio)
        IDXGIDevice1* d1 = nullptr;
        if (SUCCEEDED(c.dev->QueryInterface(__uuidof(IDXGIDevice1), (void**)&d1))) { d1->SetMaximumFrameLatency(1); d1->Release(); }
        ID3D10Multithread* mt = nullptr;
        if (SUCCEEDED(c.ctx->QueryInterface(__uuidof(ID3D10Multithread), (void**)&mt))) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
        return c;
    }();
    return g;
}

#ifdef FLUIDWIN_D3D_DEBUG
// (solo build di debug) Oggetti ancora vivi della device condivisa, una riga per oggetto, nel file f; torna il riassunto
// per tipo ("Texture2D 41, Buffer 12, ..."), oppure vuoto se il livello di debug non c'e'
inline std::string oggettiVivi(const wchar_t* f) {
    const Condivisa& c = condivisa();
    if (!c.dev) return {};
    ID3D11Debug* d = nullptr; ID3D11InfoQueue* q = nullptr;
    if (FAILED(c.dev->QueryInterface(__uuidof(ID3D11Debug), (void**)&d))) return {};
    if (FAILED(c.dev->QueryInterface(__uuidof(ID3D11InfoQueue), (void**)&q))) { d->Release(); return {}; }
    q->ClearStoredMessages(); q->SetMessageCountLimit(1000000);
    d->ReportLiveDeviceObjects(D3D11_RLDO_DETAIL);   // (anche gli oggetti interni di Direct2D e DirectComposition)
    std::map<std::string, int> conta;
    FILE* out = _wfopen(f, L"w");
    const UINT64 n = q->GetNumStoredMessages();
    for (UINT64 i = 0; i < n; i++) {
        SIZE_T l = 0;
        if (FAILED(q->GetMessage(i, nullptr, &l)) || !l) continue;
        std::vector<char> b(l);
        D3D11_MESSAGE* m = reinterpret_cast<D3D11_MESSAGE*>(b.data());
        if (FAILED(q->GetMessage(i, m, &l))) continue;
        const std::string s(m->pDescription, m->DescriptionByteLength ? m->DescriptionByteLength - 1 : 0);
        if (out) fprintf(out, "%s\n", s.c_str());
        const size_t p = s.find("Live ");
        if (p != std::string::npos) { const size_t e = s.find(' ', p + 5); conta[s.substr(p + 5, e == std::string::npos ? std::string::npos : e - p - 5)]++; }
    }
    if (out) fclose(out);
    q->ClearStoredMessages(); q->SetMessageCountLimit(4096);
    q->Release(); d->Release();
    std::string r;
    for (const auto& [t, k] : conta) r += t + " " + std::to_string(k) + ", ";
    return r;
}
#endif

}  // namespace gpu
