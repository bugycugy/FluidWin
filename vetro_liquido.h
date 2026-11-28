// Motore ottico "Liquid Glass" e divisione gelatinosa (SDF Smooth Union + rifrazione fisica di Snell).
// Disegna in un unico passaggio HLSL (MRT) sia la maschera alfa analitica per il BackdropBrush vivo di DWM,
// sia la corona rifrattiva (profilo convex squircle, legge di Snell con leggera dispersione cromatica,
// ombra interna di spessore, tinta e riflesso speculare lungo le normali del vetro che si divide a goccia).
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <d2d1.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include "gpu.h"

namespace vetroliquido {

using Microsoft::WRL::ComPtr;

// Parametri ottici e fisici della lente Liquid Glass (tarabili anche dal laboratorio).
struct Ottica {
    float spessore = 46.0f;       // spessore virtuale della lente (px a 100% DPI)
    float bezel = 26.0f;          // larghezza della corona curva ai bordi (px a 100% DPI)
    float ior = 1.85f;            // indice di rifrazione (legge di Snell)
    float dispersione = 0.045f;   // separazione cromatica prismatica R/B sui bordi curvi
    float speculare = 0.62f;      // intensita' del riflesso speculare sulle normali SDF
    float ombraInterna = 0.22f;   // scurimento morbido di spessore vicino al bordo
    float ombraEsterna = 0.26f;   // ombra portata morbida all'esterno della sagoma
    float viscosita = 1.0f;       // scala la morbidezza del collo a clessidra e della goccia
};

// Descrizione geometrica completa di un fotogramma (in coordinate locali 0..W, 0..H della finestra del vetro).
struct Scena {
    int larghezza = 0, altezza = 0;
    float dpi = 1.0f;
    int lato = 0;                 // 0 basso, 1 alto, 2 sinistra, 3 destra
    bool dividi = false;          // false = espansione unita (dock corto), true = divisione in 6 fasi (dock lungo)
    float progresso = 0.0f;       // 0 = solo dock, 1 = centro completamente aperto
    RECT dock{};                  // rettangolo del dock in coordinate locali della superficie
    RECT centro{};                // rettangolo finale del centro di controllo in coordinate locali
    float raggioDock = 18.0f;
    float raggioCentro = 22.0f;
    D2D1_COLOR_F tinta = {0.12f, 0.12f, 0.14f, 1.0f};
    float opacitaTinta = 0.30f;
    float luceBordo = 0.60f;
    float sfocatura = 18.0f;
    bool soloShader = false;      // true nel banco di prova standalone: lo shader disegna anche il corpo sfocato interno
    Ottica ottica{};
};

// Costanti allineate a 16 byte per il Pixel Shader HLSL.
struct alignas(16) CostantiGpu {
    float risW, risH, dpi, modalita;           // modalita: 0 = singolo/unito, 1 = split con ponte, 2 = split con goccia/separato
    float dockCx, dockCy, dockHw, dockHh;      // centro e mezze dimensioni del dock
    float bollaCx, bollaCy, bollaHw, bollaHh;  // centro e mezze dimensioni della bolla superiore (centro di controllo)
    float ponteAx, ponteAy, ponteBx, ponteBy;  // estremi del collo viscoso o della goccia pendente
    float raggioDock, raggioBolla, raggioPonte, kUnioneDB;
    float kUnionePonte, meniscoX, meniscoY, meniscoR;
    float kMenisco, spessore, bezel, ior;
    float dispersione, speculare, ombraInt, ombraEst;
    float tintaR, tintaG, tintaB, opacitaTinta;
    float luceBordo, sfocatura, haSfondo, soloShader;
    float bgOffX, bgOffY, bgW, bgH;            // mappatura dalla finestra vetro alla texture di sfondo catturata
};

namespace mat {

inline float clamp01(float x) { return std::clamp(x, 0.0f, 1.0f); }
inline float liscio(float a, float b, float x) {
    const float t = clamp01((x - a) / std::max(1e-5f, b - a));
    return t * t * (3.0f - 2.0f * t);
}
inline float piuLiscio(float a, float b, float x) {
    const float t = clamp01((x - a) / std::max(1e-5f, b - a));
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}
inline float mixf(float a, float b, float t) { return a + (b - a) * t; }

inline float sdRoundedBox(float px, float py, float bx, float by, float r) {
    const float rr = std::min(r, std::min(bx, by));
    const float qx = std::fabs(px) - bx + rr;
    const float qy = std::fabs(py) - by + rr;
    const float mx = std::max(qx, 0.0f), my = std::max(qy, 0.0f);
    return std::min(std::max(qx, qy), 0.0f) + std::hypot(mx, my) - rr;
}

inline float sdGocciaConica(float px, float py, float ax, float ay, float bx, float by, float ra, float rb) {
    const float pax = px - ax, pay = py - ay;
    const float bax = bx - ax, bay = by - ay;
    const float denom = bax * bax + bay * bay;
    const float h = denom > 1e-5f ? clamp01((pax * bax + pay * bay) / denom) : 0.0f;
    return std::hypot(pax - bax * h, pay - bay * h) - mixf(ra, rb, h);
}

inline float smin(float a, float b, float k) {
    if (k <= 0.001f) return std::min(a, b);
    const float h = std::max(k - std::fabs(a - b), 0.0f) / k;
    return std::min(a, b) - h * h * k * 0.25f;
}

} // namespace mat

// Traduce i parametri ad alto livello dei 6 passaggi nei primitivi SDF esatti per il fotogramma corrente.
inline CostantiGpu calcolaFotogramma(const Scena& s) {
    using namespace mat;
    CostantiGpu c{};
    const float d = std::max(0.5f, s.dpi);
    c.risW = (float)std::max(1, s.larghezza);
    c.risH = (float)std::max(1, s.altezza);
    c.dpi = d;

    const float dL = (float)s.dock.left, dT = (float)s.dock.top, dR = (float)s.dock.right, dB = (float)s.dock.bottom;
    const float cL = (float)s.centro.left, cT = (float)s.centro.top, cR = (float)s.centro.right, cB = (float)s.centro.bottom;

    const float p = clamp01(s.progresso);
    c.raggioDock = std::max(2.0f, s.raggioDock);
    c.raggioBolla = std::max(2.0f, mixf(s.raggioDock, s.raggioCentro, liscio(0.08f, 0.55f, p)));

    c.spessore = s.ottica.spessore * d;
    c.bezel = s.ottica.bezel * d;
    c.ior = std::clamp(s.ottica.ior, 1.05f, 3.0f);
    c.dispersione = s.ottica.dispersione;
    c.speculare = s.ottica.speculare;
    c.ombraInt = s.ottica.ombraInterna;
    c.ombraEst = s.ottica.ombraEsterna;
    c.tintaR = s.tinta.r; c.tintaG = s.tinta.g; c.tintaB = s.tinta.b;
    // La stessa legge di opacita' di disegnaSuperficie in FluidWin
    const float op = clamp01(s.opacitaTinta);
    c.opacitaTinta = op + 0.12f * (1.0f - op);
    c.luceBordo = clamp01(s.luceBordo);
    c.sfocatura = std::max(0.0f, s.sfocatura * d);
    c.soloShader = s.soloShader ? 1.0f : 0.0f;

    // Caso 0: solo dock a riposo, oppure animazione classica unita (dock corto)
    if (p <= 0.0005f || !s.dividi) {
        c.modalita = 0.0f;
        RECT unione = s.dock;
        if (p > 0.0005f) UnionRect(&unione, &s.dock, &s.centro);
        const float uL = mixf(dL, (float)unione.left, p);
        const float uT = mixf(dT, (float)unione.top, p);
        const float uR = mixf(dR, (float)unione.right, p);
        const float uB = mixf(dB, (float)unione.bottom, p);
        c.dockCx = (uL + uR) * 0.5f;
        c.dockCy = (uT + uB) * 0.5f;
        c.dockHw = std::max(1.0f, (uR - uL) * 0.5f);
        c.dockHh = std::max(1.0f, (uB - uT) * 0.5f);
        c.raggioDock = mixf(s.raggioDock, s.raggioCentro, p);
        return c;
    }

    // Caso 1 & 2: Divisione gelatinosa in 6 passaggi lungo l'asse normale del dock!
    // Lavoriamo in coordinate astratte (lungo il dock = T, normale dal bordo verso l'interno = N):
    //   lato 0 (basso):    T = x,  N cresce verso -y (verso l'alto)
    //   lato 1 (alto):     T = x,  N cresce verso +y (verso il basso)
    //   lato 2 (sinistra): T = y,  N cresce verso +x (verso destra)
    //   lato 3 (destra):   T = y,  N cresce verso -x (verso sinistra)
    const bool vert = (s.lato >= 2);
    const float segnoN = (s.lato == 1 || s.lato == 2) ? 1.0f : -1.0f;
    const float baseEsterna = (s.lato == 0) ? dB : (s.lato == 1) ? dT : (s.lato == 2) ? dL : dR;

    auto daTN = [&](float tCoord, float nCoord, float& outX, float& outY) {
        const float nFis = baseEsterna + segnoN * nCoord;
        if (vert) { outX = nFis; outY = tCoord; }
        else      { outX = tCoord; outY = nFis; }
    };

    const float tDockC = vert ? (dT + dB) * 0.5f : (dL + dR) * 0.5f;
    const float wDock  = vert ? (dB - dT) : (dR - dL);
    const float hDock  = vert ? (dR - dL) : (dB - dT);

    const float tCentroF = vert ? (cT + cB) * 0.5f : (cL + cR) * 0.5f;
    const float wCentroF = vert ? (cB - cT) : (cR - cL);
    const float hCentroF = vert ? (cR - cL) : (cB - cT);

    // Distanza normale del bordo inferiore e superiore finale del Centro rispetto a baseEsterna
    const float cBordoVicino = (s.lato == 0) ? cB : (s.lato == 1) ? cT : (s.lato == 2) ? cL : cR;
    const float nCentroBotF = std::max(hDock + 8.0f * d, (cBordoVicino - baseEsterna) * segnoN);
    const float nCentroTopF = nCentroBotF + hCentroF;

    const float visc = std::clamp(s.ottica.viscosita, 0.4f, 1.8f);

    // Trazione elastica del tetto del dock mentre la bolla tira verso l'alto, seguita da morbido rilascio allo snap (p ~ 0.75)
    const float trazioneDock = std::sin(clamp01((p - 0.12f) / 0.63f) * 3.14159265f) * (3.5f * d * visc) * (1.0f - liscio(0.73f, 0.80f, p));
    const float rimbalzoDock = (p > 0.75f) ? -std::sin((p - 0.75f) / 0.25f * 3.14159265f * 2.0f) * std::exp(-(p - 0.75f) * 14.0f) * (2.5f * d) : 0.0f;
    const float hDockAtt = std::max(4.0f, hDock + trazioneDock + rimbalzoDock);

    float dCx = 0, dCy = 0;
    daTN(tDockC, hDockAtt * 0.5f, dCx, dCy);
    c.dockCx = dCx; c.dockCy = dCy;
    c.dockHw = (vert ? hDockAtt : wDock) * 0.5f;
    c.dockHh = (vert ? wDock : hDockAtt) * 0.5f;

    // Evoluzione dei 6 passaggi della bolla superiore B(p):
    //  [0.00..0.20] Passaggio 2: si allunga verso l'alto restando larga quasi quanto il dock
    //  [0.20..0.42] Passaggio 3: stringe i fianchi formando le spalle piegate, ancora immersa sotto
    //  [0.42..0.75] Passaggio 4: sale verso la quota finale, unita dal collo viscoso a clessidra
    //  [0.75..0.88] Passaggio 5: rottura del collo! Resta la puntina a goccia sotto il Centro
    //  [0.88..1.00] Passaggio 6: goccia riassorbita, due finestre separate pulite
    const float kLarghezza = piuLiscio(0.16f, 0.52f, p);
    const float wBolla = mixf(wDock, wCentroF, kLarghezza);
    const float tBolla = mixf(tDockC, tCentroF, piuLiscio(0.14f, 0.58f, p));

    // Quota superiore della bolla: parte subito morbida gia' nel passaggio 2
    const float kTop = 1.0f - std::pow(1.0f - p, 2.25f);
    // Leggerissimo overshoot elastico dopo lo stacco della goccia
    const float guizzoStacco = (p > 0.75f) ? std::sin((p - 0.75f) / 0.25f * 3.14159265f) * (2.5f * d) * (1.0f - p) * 4.0f : 0.0f;
    const float nTop = mixf(hDock, nCentroTopF, kTop) + guizzoStacco;

    // Quota inferiore della bolla:
    //  - Passaggio 2 (0.00..0.20): ancorata alla base mentre il corpo si allunga verso l'alto
    //  - Passaggio 3 (0.20..0.42): sale nel corpo del dock piegando i fianchi (spalle gelatinose)
    //  - Passaggio 4 (0.42..0.75): emerge nettamente sopra il dock aprendo un bel varco per il collo a clessidra!
    float nBot = 0.0f;
    if (p < 0.40f) {
        nBot = mixf(0.0f, std::max(0.0f, hDock - 6.0f * d), liscio(0.18f, 0.40f, p));
    } else {
        // Piccola apertura extra durante la clessidra (p ~ 0.58) per esaltare le due anse laterali a "C" prima dell'assestamento
        const float arcoClessidra = std::sin(clamp01((p - 0.40f) / 0.45f) * 3.14159265f) * (10.0f * d);
        nBot = mixf(std::max(0.0f, hDock - 6.0f * d), nCentroBotF, piuLiscio(0.40f, 0.66f, p)) + arcoClessidra;
    }
    nBot += guizzoStacco * 0.6f;
    const float hBolla = std::max(14.0f * d, nTop - nBot);

    float bCx = 0, bCy = 0;
    daTN(tBolla, nBot + hBolla * 0.5f, bCx, bCy);
    c.bollaCx = bCx; c.bollaCy = bCy;
    c.bollaHw = (vert ? hBolla : wBolla) * 0.5f;
    c.bollaHh = (vert ? wBolla : hBolla) * 0.5f;

    const float pSnap = 0.75f;
    if (p < pSnap) {
        // Passaggi 2, 3 e 4: fusione continua + collo a clessidra (uPonteA = centro del collo, uPonteB = mezze dimensioni)
        c.modalita = 1.0f;
        // Raccordo diretto Dock-Bolla: crea le spalle morbide nel passaggio 3, poi lascia posto al collo centrale nel passaggio 4
        c.kUnioneDB = (24.0f * d * visc) * liscio(0.04f, 0.22f, p) * (1.0f - liscio(0.36f, 0.50f, p));

        // Collo centrale a box arrotondato: contenuto interamente sopra la meta' del dock (zero sporgenza sotto il fondo!)
        const float uCollo = clamp01((p - 0.36f) / (pSnap - 0.36f));
        const float mezzaLargMax = std::min(wCentroF * 0.28f, 76.0f * d);
        const float mezzaLargMin = 1.6f * d;
        const float hwCollo = mixf(mezzaLargMax, mezzaLargMin, piuLiscio(0.0f, 1.0f, uCollo));

        const float nColloBasso = std::max(14.0f * d, hDockAtt * 0.52f);
        const float nColloAlto  = std::max(nColloBasso + 4.0f * d, nBot + 18.0f * d);
        const float hhCollo = (nColloAlto - nColloBasso) * 0.5f;

        daTN(mixf(tDockC, tBolla, 0.75f), (nColloBasso + nColloAlto) * 0.5f, c.ponteAx, c.ponteAy);
        c.ponteBx = vert ? hhCollo : hwCollo;
        c.ponteBy = vert ? hwCollo : hhCollo;
        c.raggioPonte = std::min(hwCollo, hhCollo);
        c.kUnionePonte = mixf(30.0f * d * visc, 14.0f * d * visc, uCollo) * liscio(0.30f, 0.42f, p);
    } else {
        // Passaggio 5 (goccia conica pendente dopo la rottura) -> Passaggio 6 (completamente separate)
        c.modalita = 2.0f;
        c.kUnioneDB = 0.0f;
        const float uDopo = clamp01((p - pSnap) / 0.16f);   // 0 allo strappo (p=0.75), 1 riassorbita (p=0.91)
        const float vivo = 1.0f - piuLiscio(0.0f, 1.0f, uDopo);

        // Punta a goccia conica sotto il bordo inferiore del Centro (disegno 5!):
        // base larga dentro il bordo inferiore del Centro che scende a punta verso il dock
        const float varco = std::max(12.0f * d, nBot - hDockAtt);
        const float sporgenzaGoccia = std::min(varco * 0.68f, 21.0f * d * visc) * vivo;
        c.raggioPonte = (2.2f * d) * vivo;                  // raggio della punta inferiore
        c.kMenisco = (12.5f * d * visc) * vivo;             // raggio della base conica dentro il Centro (riusa slot)
        c.kUnionePonte = (13.5f * d * visc) * vivo;         // raccordo morbido col fondo del Centro
        daTN(tBolla, nBot + 5.0f * d, c.ponteAx, c.ponteAy);
        daTN(tBolla, nBot - sporgenzaGoccia, c.ponteBx, c.ponteBy);

        // Piccolo menisco opposto sul tetto del dock appena staccato
        const float vivoMenisco = 1.0f - piuLiscio(0.0f, 0.72f, uDopo);
        c.meniscoR = (4.5f * d * visc) * vivoMenisco;
        daTN(tBolla, hDockAtt + std::min(varco * 0.24f, 6.5f * d * visc) * vivoMenisco, c.meniscoX, c.meniscoY);
    }

    return c;
}

// Stessa SDF valutabile su CPU (per eventuali controlli di regione/hit-test o diagnostica).
inline float distanzaCpu(float px, float py, const CostantiGpu& c) {
    using namespace mat;
    const float dDock = sdRoundedBox(px - c.dockCx, py - c.dockCy, c.dockHw, c.dockHh, c.raggioDock);
    if (c.modalita < 0.5f) return dDock;
    const float dBolla = sdRoundedBox(px - c.bollaCx, py - c.bollaCy, c.bollaHw, c.bollaHh, c.raggioBolla);
    if (c.modalita < 1.5f) {
        float d = smin(dDock, dBolla, c.kUnioneDB);
        if (c.kUnionePonte > 0.01f) {
            const float dCollo = sdRoundedBox(px - c.ponteAx, py - c.ponteAy, c.ponteBx, c.ponteBy, c.raggioPonte);
            d = smin(d, dCollo, c.kUnionePonte);
        }
        return d;
    }
    float dTop = dBolla;
    if (c.kUnionePonte > 0.05f) {
        const float dGoccia = sdGocciaConica(px, py, c.ponteAx, c.ponteAy, c.ponteBx, c.ponteBy, c.kMenisco, c.raggioPonte);
        dTop = smin(dTop, dGoccia, c.kUnionePonte);
    }
    float dBot = dDock;
    if (c.meniscoR > 0.05f) {
        const float dMen = std::hypot(px - c.meniscoX, py - c.meniscoY) - c.meniscoR;
        dBot = smin(dBot, dMen, c.meniscoR * 2.2f);
    }
    return std::min(dTop, dBot);
}

// Rettangolo della bolla superiore (in coordinate locali della superficie) per ritagliare e far comparire il contenuto del Centro.
inline D2D1_RECT_F rettangoloBolla(const CostantiGpu& c) {
    if (c.modalita < 0.5f) {
        return {c.dockCx - c.dockHw, c.dockCy - c.dockHh, c.dockCx + c.dockHw, c.dockCy + c.dockHh};
    }
    return {c.bollaCx - c.bollaHw, c.bollaCy - c.bollaHh, c.bollaCx + c.bollaHw, c.bollaCy + c.bollaHh};
}

// Shader HLSL (Vertex + Pixel MRT: SV_Target0 = lente ottica Liquid Glass, SV_Target1 = maschera alfa SDF per DWM).
inline const char* CODICE_HLSL = R"hlsl(
cbuffer Parametri : register(b0) {
    float2 uRis; float uDpi; float uModalita;
    float2 uDockC; float2 uDockH;
    float2 uBollaC; float2 uBollaH;
    float2 uPonteA; float2 uPonteB;
    float uRDock; float uRBolla; float uRPonte; float uKDB;
    float uKPonte; float2 uMenisco; float uMeniscoR;
    float uKMenisco; float uSpessore; float uBezel; float uIOR;
    float uDisp; float uSpeculare; float uOmbraInt; float uOmbraEst;
    float3 uTinta; float uOpTinta;
    float uLuceBordo; float uSfocatura; float uHaSfondo; float uSoloShader;
    float2 uBgOff; float2 uBgDim;
};

Texture2D texSfondo : register(t0);
SamplerState smpLin : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut vsMain(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.pos = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
    return o;
}

float sdRoundedBox(float2 p, float2 b, float r) {
    float rr = min(r, min(b.x, b.y));
    float2 q = abs(p) - b + rr;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - rr;
}

float sdTaperedDrop(float2 p, float2 a, float2 b, float ra, float rb) {
    float2 pa = p - a, ba = b - a;
    float denom = dot(ba, ba);
    float h = denom > 1e-5 ? saturate(dot(pa, ba) / denom) : 0.0;
    return length(pa - ba * h) - lerp(ra, rb, h);
}

float smin(float a, float b, float k) {
    if (k <= 0.001) return min(a, b);
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

float sceneSDF(float2 p) {
    float dDock = sdRoundedBox(p - uDockC, uDockH, uRDock);
    if (uModalita < 0.5) return dDock;

    float dBolla = sdRoundedBox(p - uBollaC, uBollaH, uRBolla);
    if (uModalita < 1.5) {
        float d = smin(dDock, dBolla, uKDB);
        if (uKPonte > 0.01) {
            float dCollo = sdRoundedBox(p - uPonteA, uPonteB, uRPonte);
            d = smin(d, dCollo, uKPonte);
        }
        return d;
    }

    float dTop = dBolla;
    if (uKPonte > 0.05) {
        float dGoccia = sdTaperedDrop(p, uPonteA, uPonteB, uKMenisco, uRPonte);
        dTop = smin(dTop, dGoccia, uKPonte);
    }
    float dBot = dDock;
    if (uMeniscoR > 0.05) {
        float dMen = length(p - uMenisco) - uMeniscoR;
        dBot = smin(dBot, dMen, uMeniscoR * 2.2);
    }
    return min(dTop, dBot);
}

// Profilo Convex Squircle di archisvaze: h(t) = (1 - (1 - t)^4)^(1/4) e la sua derivata analitica esatta
void profiloSuperficie(float t, out float h, out float dh) {
    float s = clamp(1.0 - t, 0.002, 0.9995);
    float s2 = s * s;
    float s3 = s2 * s;
    float s4 = s2 * s2;
    float base = max(1.0 - s4, 1e-6);
    h = pow(base, 0.25);
    dh = s3 * pow(base, -0.75);
}

float spostamentoSnell(float h, float dh, float spessore, float bezel, float ior) {
    float angolo = atan(dh * (spessore / max(bezel, 1.0)));
    float sinR = clamp(sin(angolo) / max(ior, 1.01), -0.999, 0.999);
    float thetaR = asin(sinR);
    return h * spessore * (tan(angolo) - tan(thetaR));
}

float3 campionaSfondo(float2 pxLocale, float raggioBlur) {
    float2 uvBase = (pxLocale + uBgOff) / max(uBgDim, float2(1.0, 1.0));
    if (raggioBlur < 0.6) return texSfondo.SampleLevel(smpLin, saturate(uvBase), 0.0).rgb;

    static const float2 disco[16] = {
        float2(-0.94201, -0.39906), float2( 0.94558, -0.76890),
        float2(-0.09418, -0.92938), float2( 0.34495,  0.29387),
        float2(-0.91588, -0.45771), float2(-0.81544,  0.48568),
        float2(-0.38277, -0.56071), float2(-0.12675,  0.84686),
        float2( 0.89642,  0.41254), float2( 0.18150, -0.30020),
        float2(-0.01445, -0.16001), float2( 0.59614,  0.71118),
        float2( 0.49742, -0.47280), float2( 0.80685,  0.04588),
        float2(-0.32490, -0.03965), float2(-0.60975,  0.06566)
    };
    float2 passo = raggioBlur / max(uBgDim, float2(1.0, 1.0));
    float3 somma = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int i = 0; i < 16; ++i) {
        somma += texSfondo.SampleLevel(smpLin, saturate(uvBase + disco[i] * passo), 0.0).rgb;
    }
    return somma * (1.0 / 16.0);
}

struct PSOut {
    float4 lente    : SV_Target0;
    float4 maschera : SV_Target1;
};

PSOut psMain(VSOut i) {
    PSOut o;
    float2 p = i.uv * uRis;
    float sd = sceneSDF(p);

    // Anti-aliasing subpixel lungo l'intero contorno organico
    float maskAlpha = 1.0 - smoothstep(-0.75, 0.75, sd);

    if (maskAlpha <= 0.001) {
        // All'esterno del vetro: solo l'ombra portata morbida
        float sigma = max(14.0 * uDpi, 1.0);
        float sh = uOmbraEst * exp(-(sd * sd) / (sigma * sigma)) * 0.52;
        o.lente = float4(0.0, 0.0, 0.0, sh);
        o.maschera = float4(0.0, 0.0, 0.0, 0.0);
        return o;
    }

    float distDalBordo = max(-sd, 0.0);
    float bezel = max(4.0, uBezel);
    float t = saturate(distDalBordo / bezel);

    // Gradiente normale centrato (punta verso l'esterno della sagoma)
    float eps = 0.65;
    float gx = sceneSDF(p + float2(eps, 0.0)) - sceneSDF(p - float2(eps, 0.0));
    float gy = sceneSDF(p + float2(0.0, eps)) - sceneSDF(p - float2(0.0, eps));
    float gLen = length(float2(gx, gy));
    float2 grad = gLen > 1e-5 ? float2(gx, gy) / gLen : float2(0.0, -1.0);

    float h, dh;
    profiloSuperficie(t, h, dh);

    // 1) Rifrazione fisica di Snell con dispersione cromatica RGB sottile sui bordi curvi
    float3 colRefr = float3(0.0, 0.0, 0.0);
    float pesoLente = 0.0;
    if (uHaSfondo > 0.5) {
        float dispR = spostamentoSnell(h, dh, uSpessore, bezel, max(1.02, uIOR - uDisp));
        float dispG = spostamentoSnell(h, dh, uSpessore, bezel, uIOR);
        float dispB = spostamentoSnell(h, dh, uSpessore, bezel, uIOR + uDisp);

        // Sfocatura minore proprio sul filo della lente (effetto vetro bagnato nitido di iOS 26), piena al centro
        float blurQui = uSfocatura * lerp(0.28, 1.0, smoothstep(0.0, 0.85, t));
        float rC = campionaSfondo(p - grad * dispR, blurQui * 0.65).r;
        float gC = campionaSfondo(p - grad * dispG, blurQui).g;
        float bC = campionaSfondo(p - grad * dispB, blurQui * 0.65).b;
        colRefr = float3(rC, gC, bC);

        // Leggera saturazione ottica come nel filtro di archisvaze
        float lum = dot(colRefr, float3(0.2126, 0.7152, 0.0722));
        colRefr = saturate(lerp(float3(lum, lum, lum), colRefr, 1.22));

        // Nel dock reale (uSoloShader == 0) la corona rifrattiva sfuma sul BackdropBrush vivo di DWM al centro;
        // nel laboratorio standalone (uSoloShader == 1) copre l'intera forma.
        pesoLente = (uSoloShader > 0.5) ? 1.0 : (1.0 - smoothstep(0.45, 0.98, t));
    }

    // 2) Ombra interna morbida di spessore lungo il contorno
    float fasciaInt = 1.0 - smoothstep(0.0, bezel * 0.62, distDalBordo);
    float aOmbraInt = saturate(fasciaInt * uOmbraInt * 0.45);

    // 3) Riflesso speculare direzionale + riflesso incidente sul bordo superiore (segue anche la clessidra e la goccia!)
    float2 dirLuce1 = normalize(float2(-0.38, -0.925));
    float2 dirLuce2 = normalize(float2( 0.45,  0.89));
    float dotAlto = saturate(dot(grad, dirLuce1));
    float dotControluce = saturate(dot(grad, dirLuce2)) * 0.45;
    float rimCaduta = 1.0 - smoothstep(0.0, bezel * 0.46, distDalBordo);
    float specCurva = pow(saturate(dotAlto + dotControluce) * rimCaduta, 1.35) * uSpeculare;

    // Filo luminoso sottile di Fresnel proprio lungo il labbro del vetro (uLuceBordo delle Impostazioni di FluidWin)
    float filo = (1.0 - smoothstep(0.0, 1.8 * uDpi, distDalBordo));
    float luceCima = filo * uLuceBordo * lerp(0.36, 0.95, saturate(-grad.y));

    // Leggera iridescenza fredda/calda sul riflesso speculare
    float3 colSpec = lerp(float3(0.94, 0.97, 1.0), float3(1.0, 0.98, 0.95), dotAlto);
    float aSpec = saturate(specCurva * 0.78 + luceCima * 0.85);

    // Catena Porter-Duff esatta in alpha premoltiplicato sopra il BackdropBrush di DWM
    float3 c = colRefr * pesoLente;
    float  a = pesoLente;

    c = c * (1.0 - aOmbraInt);
    a = 1.0 - (1.0 - a) * (1.0 - aOmbraInt);

    c = c * (1.0 - uOpTinta) + uTinta * uOpTinta;
    a = 1.0 - (1.0 - a) * (1.0 - uOpTinta);

    c = c * (1.0 - aSpec) + colSpec * aSpec;
    a = 1.0 - (1.0 - a) * (1.0 - aSpec);

    o.lente = float4(c * maskAlpha, a * maskAlpha);
    o.maschera = float4(maskAlpha, maskAlpha, maskAlpha, maskAlpha);
    return o;
}
)hlsl";

// Gestore delle risorse GPU (shader, swap chain gemelle Lente + Maschera e texture dello sfondo catturato).
class Motore {
public:
    bool pronto() const { return vs && ps && cb && smp; }

    bool inizializza(ID3D11Device* device, ID3D11DeviceContext* context) {
        if (!device || !context) return false;
        if (dev.Get() == device && pronto()) return true;
        chiudi();
        dev = device;
        ctx = context;

        ComPtr<ID3DBlob> bvs, bps, err;
        if (FAILED(D3DCompile(CODICE_HLSL, std::strlen(CODICE_HLSL), nullptr, nullptr, nullptr,
                              "vsMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bvs, &err))) return false;
        if (FAILED(D3DCompile(CODICE_HLSL, std::strlen(CODICE_HLSL), nullptr, nullptr, nullptr,
                              "psMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bps, &err))) return false;
        if (FAILED(dev->CreateVertexShader(bvs->GetBufferPointer(), bvs->GetBufferSize(), nullptr, &vs))) return false;
        if (FAILED(dev->CreatePixelShader(bps->GetBufferPointer(), bps->GetBufferSize(), nullptr, &ps))) return false;

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = (UINT)((sizeof(CostantiGpu) + 15) & ~15u);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(dev->CreateBuffer(&bd, nullptr, &cb))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        return SUCCEEDED(dev->CreateSamplerState(&sd, &smp));
    }

    // Assicura che le due swap chain di composizione (lente ottica e maschera SDF) siano almeno (w, h).
    // Ritorna true se le swap chain sono state ricreate o ridimensionate.
    bool assicuraSuperfici(int w, int h, bool& ricreate) {
        ricreate = false;
        if (!pronto() || w < 2 || h < 2) return false;
        const UINT uw = (UINT)std::clamp(w, 16, 4096);
        const UINT uh = (UINT)std::clamp(h, 16, 4096);
        if (scLente && scMaschera && uw <= capW && uh <= capH) return true;

        // Crescita con piccolo margine per non riallocare a ogni singolo pixel durante un'animazione
        const UINT nw = std::min(4096u, std::max(uw, (capW * 5) / 4 + 64));
        const UINT nh = std::min(4096u, std::max(uh, (capH * 5) / 4 + 64));

        rtvLente.Reset(); rtvMaschera.Reset();
        if (!scLente || !scMaschera) {
            ComPtr<IDXGIDevice> dd;
            ComPtr<IDXGIAdapter> ad;
            ComPtr<IDXGIFactory2> fab;
            if (FAILED(dev.As(&dd)) || FAILED(dd->GetAdapter(&ad)) ||
                FAILED(ad->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(fab.GetAddressOf())))) return false;

            DXGI_SWAP_CHAIN_DESC1 sd{};
            sd.Width = nw; sd.Height = nh;
            sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

            scLente.Reset(); scMaschera.Reset();
            if (FAILED(fab->CreateSwapChainForComposition(dev.Get(), &sd, nullptr, &scLente)) ||
                FAILED(fab->CreateSwapChainForComposition(dev.Get(), &sd, nullptr, &scMaschera))) {
                scLente.Reset(); scMaschera.Reset();
                return false;
            }
            ricreate = true;
        } else {
            if (FAILED(scLente->ResizeBuffers(2, nw, nh, DXGI_FORMAT_B8G8R8A8_UNORM, 0)) ||
                FAILED(scMaschera->ResizeBuffers(2, nw, nh, DXGI_FORMAT_B8G8R8A8_UNORM, 0))) {
                scLente.Reset(); scMaschera.Reset(); capW = capH = 0;
                return false;
            }
        }
        capW = nw; capH = nh;
        ComPtr<ID3D11Texture2D> b0, b1;
        if (FAILED(scLente->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(b0.GetAddressOf()))) ||
            FAILED(scMaschera->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(b1.GetAddressOf()))) ||
            FAILED(dev->CreateRenderTargetView(b0.Get(), nullptr, &rtvLente)) ||
            FAILED(dev->CreateRenderTargetView(b1.Get(), nullptr, &rtvMaschera))) return false;
        return true;
    }

    // Carica una bitmap BGRA (es. catturata dallo schermo prima dell'apertura del Centro, o sfondo del laboratorio)
    // associandola al rettangolo schermo `areaSchermo` da cui proviene.
    bool impostaSfondoPixel(const void* pixelBgra, int w, int h, int strideByte, const RECT& areaSchermo) {
        if (!dev || !pixelBgra || w < 2 || h < 2) return false;
        srvSfondo.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)w; td.Height = (UINT)h;
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8X8_UNORM;   // ignora eventuali alfa sporchi di GDI a costo zero
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{pixelBgra, (UINT)strideByte, 0};
        ComPtr<ID3D11Texture2D> tex;
        if (FAILED(dev->CreateTexture2D(&td, &init, &tex)) ||
            FAILED(dev->CreateShaderResourceView(tex.Get(), nullptr, &srvSfondo))) return false;
        rettSfondo = areaSchermo;
        return true;
    }

    // Cattura dallo schermo la regione `area` (e se `escludiDock` non e' vuoto, riempie i pixel coperti dal dock
    // con i pixel puliti immediatamente adiacenti sopra il dock, cosi' le icone del dock non finiscono mai rifratte).
    bool catturaSchermo(const RECT& area, const RECT& escludiDock = {}) {
        const int w = area.right - area.left, h = area.bottom - area.top;
        if (!dev || w < 4 || h < 4 || w > 4096 || h > 4096) return false;
        HDC sch = GetDC(nullptr);
        if (!sch) return false;
        HDC mem = CreateCompatibleDC(sch);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;   // dall'alto in basso
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        UINT* px = nullptr;
        HBITMAP bmp = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0) : nullptr;
        bool ok = false;
        if (bmp && px) {
            HGDIOBJ vecchia = SelectObject(mem, bmp);
            if (BitBlt(mem, 0, 0, w, h, sch, area.left, area.top, SRCCOPY) && GdiFlush()) {
                // Se il dock era gia' visibile dentro `area`, estende la riga o colonna pulita subito fuori dal dock
                // evitando che le icone del dock finiscano campionate nella corona rifrattiva di Snell
                RECT inter{};
                if (!IsRectEmpty(&escludiDock) && IntersectRect(&inter, &area, &escludiDock)) {
                    const int x0 = std::clamp((int)(inter.left - area.left), 0, w);
                    const int x1 = std::clamp((int)(inter.right - area.left), 0, w);
                    const int y0 = std::clamp((int)(inter.top - area.top), 0, h);
                    const int y1 = std::clamp((int)(inter.bottom - area.top), 0, h);
                    const int spazioVert = std::max(y0, h - y1);
                    const int spazioOriz = std::max(x0, w - x1);
                    if (spazioOriz > spazioVert && x1 > x0) {
                        const int colSorgente = (x0 >= 2) ? (x0 - 2) : (x1 + 2 < w ? x1 + 2 : -1);
                        if (colSorgente >= 0) {
                            for (int y = y0; y < y1; ++y) {
                                const UINT col = px[(size_t)y * w + colSorgente];
                                for (int x = x0; x < x1; ++x) px[(size_t)y * w + x] = col;
                            }
                        }
                    } else {
                        const int rigaSorgente = (y0 >= 2) ? (y0 - 2) : (y1 + 2 < h ? y1 + 2 : -1);
                        if (rigaSorgente >= 0 && x1 > x0) {
                            for (int y = y0; y < y1; ++y) {
                                std::memcpy(&px[(size_t)y * w + x0], &px[(size_t)rigaSorgente * w + x0], (size_t)(x1 - x0) * sizeof(UINT));
                            }
                        }
                    }
                }
                ok = impostaSfondoPixel(px, w, h, w * 4, area);
            }
            SelectObject(mem, vecchia);
            DeleteObject(bmp);
        }
        if (mem) DeleteDC(mem);
        ReleaseDC(nullptr, sch);
        return ok;
    }

    void svuotaSfondo() { srvSfondo.Reset(); rettSfondo = {}; }
    bool haSfondo() const { return srvSfondo != nullptr; }

    // Disegna un fotogramma completo sulle due swap chain (MRT) e le presenta.
    // `origineFinestraSchermo`: angolo in alto a sinistra sullo schermo della finestra `vetro`.
    // `outCopiaLente`: se non nullo (usato dal Laboratorio), copia il backbuffer della lente prima di Present().
    bool disegna(const Scena& s, POINT origineFinestraSchermo,
                 CostantiGpu* outCostanti = nullptr, ID3D11Texture2D* outCopiaLente = nullptr) {
        if (!pronto() || !rtvLente || !rtvMaschera || s.larghezza < 2 || s.altezza < 2) return false;

        CostantiGpu c = calcolaFotogramma(s);
        if (srvSfondo && rettSfondo.right > rettSfondo.left && rettSfondo.bottom > rettSfondo.top) {
            c.haSfondo = 1.0f;
            c.bgOffX = (float)(origineFinestraSchermo.x - rettSfondo.left);
            c.bgOffY = (float)(origineFinestraSchermo.y - rettSfondo.top);
            c.bgW = (float)(rettSfondo.right - rettSfondo.left);
            c.bgH = (float)(rettSfondo.bottom - rettSfondo.top);
        } else {
            c.haSfondo = 0.0f;
            c.bgW = c.risW; c.bgH = c.risH;
        }
        if (outCostanti) *outCostanti = c;

        const float zero[4] = {0, 0, 0, 0};
        ctx->ClearRenderTargetView(rtvLente.Get(), zero);
        ctx->ClearRenderTargetView(rtvMaschera.Get(), zero);

        ID3D11RenderTargetView* bersagli[2] = {rtvLente.Get(), rtvMaschera.Get()};
        ctx->OMSetRenderTargets(2, bersagli, nullptr);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->RSSetState(nullptr);

        D3D11_VIEWPORT vp{0.0f, 0.0f, (float)s.larghezza, (float)s.altezza, 0.0f, 1.0f};
        ctx->RSSetViewports(1, &vp);
        ctx->UpdateSubresource(cb.Get(), 0, nullptr, &c, 0, 0);

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ID3D11Buffer* cbs[1] = {cb.Get()};
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ID3D11ShaderResourceView* srvs[1] = {srvSfondo.Get()};
        ctx->PSSetShaderResources(0, 1, srvs);
        ID3D11SamplerState* smps[1] = {smp.Get()};
        ctx->PSSetSamplers(0, 1, smps);

        ctx->Draw(3, 0);

        // Scollega SRV e RTV per lasciare pulito il contesto D3D11 condiviso con Direct2D e Genio
        ID3D11ShaderResourceView* nullSrv[1] = {nullptr};
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ID3D11RenderTargetView* nullRtv[2] = {nullptr, nullptr};
        ctx->OMSetRenderTargets(2, nullRtv, nullptr);

        if (outCopiaLente && scLente) {
            ComPtr<ID3D11Texture2D> buf0;
            if (SUCCEEDED(scLente->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(buf0.GetAddressOf())))) {
                D3D11_TEXTURE2D_DESC dstDesc{};
                outCopiaLente->GetDesc(&dstDesc);
                const UINT cw = std::min<UINT>((UINT)s.larghezza, std::min(capW, dstDesc.Width));
                const UINT ch = std::min<UINT>((UINT)s.altezza, std::min(capH, dstDesc.Height));
                if (cw > 0 && ch > 0) {
                    D3D11_BOX box{0, 0, 0, cw, ch, 1};
                    ctx->CopySubresourceRegion(outCopiaLente, 0, 0, 0, 0, buf0.Get(), 0, &box);
                }
            }
        }

        const HRESULT hr1 = scLente->Present(0, 0);
        const HRESULT hr2 = scMaschera->Present(0, 0);
        return SUCCEEDED(hr1) && SUCCEEDED(hr2);
    }

    IDXGISwapChain1* swapChainLente() const { return scLente.Get(); }
    IDXGISwapChain1* swapChainMaschera() const { return scMaschera.Get(); }

    void chiudi() {
        srvSfondo.Reset();
        rtvLente.Reset(); rtvMaschera.Reset();
        scLente.Reset(); scMaschera.Reset();
        smp.Reset(); cb.Reset(); ps.Reset(); vs.Reset();
        ctx.Reset(); dev.Reset();
        capW = 0; capH = 0;
        rettSfondo = {};
    }

private:
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> smp;
    ComPtr<IDXGISwapChain1> scLente;
    ComPtr<IDXGISwapChain1> scMaschera;
    ComPtr<ID3D11RenderTargetView> rtvLente;
    ComPtr<ID3D11RenderTargetView> rtvMaschera;
    ComPtr<ID3D11ShaderResourceView> srvSfondo;
    UINT capW = 0, capH = 0;
    RECT rettSfondo{};
};

} // namespace vetroliquido
