#include "codec.h"
#include "vox.h"
#include "face.h"

#include <cstdio>
#include <algorithm>

// Classic 8x8 bitmap font (CP437-style, printable ASCII 0x20-0x7E)
const uint8_t g_font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, // '!'
    {0x6C,0x6C,0x00,0x00,0x00,0x00,0x00,0x00}, // '"'
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, // '#'
    {0x18,0x7E,0xC0,0x7C,0x06,0xFC,0x18,0x00}, // '$'
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, // '%'
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, // '&'
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, // '''
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, // '('
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, // ')'
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, // '*'
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, // ','
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, // '.'
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, // '/'
    {0x7C,0xC6,0xCE,0xDE,0xF6,0xE6,0x7C,0x00}, // '0'
    {0x18,0x38,0x78,0x18,0x18,0x18,0x7E,0x00}, // '1'
    {0x7C,0xC6,0x06,0x1C,0x30,0x66,0xFE,0x00}, // '2'
    {0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00}, // '3'
    {0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x1E,0x00}, // '4'
    {0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00}, // '5'
    {0x38,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00}, // '6'
    {0xFE,0xC6,0x0C,0x18,0x30,0x30,0x30,0x00}, // '7'
    {0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00}, // '8'
    {0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00}, // '9'
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, // ':'
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, // ';'
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, // '<'
    {0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, // '='
    {0x60,0x30,0x18,0x0C,0x18,0x30,0x60,0x00}, // '>'
    {0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00}, // '?'
    {0x7C,0xC6,0xDE,0xDE,0xDC,0xC0,0x7C,0x00}, // '@'
    {0x38,0x6C,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, // 'A'
    {0xFC,0x66,0x66,0x7C,0x66,0x66,0xFC,0x00}, // 'B'
    {0x3C,0x66,0xC0,0xC0,0xC0,0x66,0x3C,0x00}, // 'C'
    {0xF8,0x6C,0x66,0x66,0x66,0x6C,0xF8,0x00}, // 'D'
    {0xFE,0x62,0x68,0x78,0x68,0x62,0xFE,0x00}, // 'E'
    {0xFE,0x62,0x68,0x78,0x68,0x60,0xF0,0x00}, // 'F'
    {0x3C,0x66,0xC0,0xC0,0xCE,0x66,0x3E,0x00}, // 'G'
    {0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, // 'H'
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'I'
    {0x1E,0x0C,0x0C,0x0C,0xCC,0xCC,0x78,0x00}, // 'J'
    {0xE6,0x66,0x6C,0x78,0x6C,0x66,0xE6,0x00}, // 'K'
    {0xF0,0x60,0x60,0x60,0x62,0x66,0xFE,0x00}, // 'L'
    {0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, // 'M'
    {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, // 'N'
    {0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, // 'O'
    {0xFC,0x66,0x66,0x7C,0x60,0x60,0xF0,0x00}, // 'P'
    {0x7C,0xC6,0xC6,0xC6,0xD6,0xDE,0x7C,0x06}, // 'Q'
    {0xFC,0x66,0x66,0x7C,0x6C,0x66,0xE6,0x00}, // 'R'
    {0x7C,0xC6,0x60,0x38,0x0C,0xC6,0x7C,0x00}, // 'S'
    {0x7E,0x5A,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'T'
    {0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, // 'U'
    {0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x10,0x00}, // 'V'
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, // 'W'
    {0xC6,0xC6,0x6C,0x38,0x6C,0xC6,0xC6,0x00}, // 'X'
    {0x66,0x66,0x66,0x3C,0x18,0x18,0x3C,0x00}, // 'Y'
    {0xFE,0xC6,0x8C,0x18,0x32,0x66,0xFE,0x00}, // 'Z'
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, // '['
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, // '\'
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, // ']'
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, // '_'
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x78,0x0C,0x7C,0xCC,0x76,0x00}, // 'a'
    {0xE0,0x60,0x7C,0x66,0x66,0x66,0xDC,0x00}, // 'b'
    {0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00}, // 'c'
    {0x1C,0x0C,0x7C,0xCC,0xCC,0xCC,0x76,0x00}, // 'd'
    {0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00}, // 'e'
    {0x1C,0x36,0x30,0x78,0x30,0x30,0x78,0x00}, // 'f'
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0x78}, // 'g'
    {0xE0,0x60,0x6C,0x76,0x66,0x66,0xE6,0x00}, // 'h'
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, // 'i'
    {0x06,0x00,0x0E,0x06,0x06,0x66,0x66,0x3C}, // 'j'
    {0xE0,0x60,0x66,0x6C,0x78,0x6C,0xE6,0x00}, // 'k'
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, // 'l'
    {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00}, // 'm'
    {0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x00}, // 'n'
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00}, // 'o'
    {0x00,0x00,0xDC,0x66,0x66,0x7C,0x60,0xF0}, // 'p'
    {0x00,0x00,0x76,0xCC,0xCC,0x7C,0x0C,0x1E}, // 'q'
    {0x00,0x00,0xDC,0x76,0x60,0x60,0xF0,0x00}, // 'r'
    {0x00,0x00,0x7C,0xC0,0x7C,0x06,0xFC,0x00}, // 's'
    {0x30,0x30,0x7C,0x30,0x30,0x34,0x18,0x00}, // 't'
    {0x00,0x00,0xCC,0xCC,0xCC,0xCC,0x76,0x00}, // 'u'
    {0x00,0x00,0xC6,0xC6,0xC6,0x6C,0x38,0x00}, // 'v'
    {0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00}, // 'w'
    {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, // 'x'
    {0x00,0x00,0xC6,0xC6,0xCE,0x76,0x06,0x7C}, // 'y'
    {0x00,0x00,0xFC,0x98,0x30,0x64,0xFC,0x00}, // 'z'
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, // '{'
    {0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, // '|'
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, // '}'
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}, // '~'
};

void sdlDrawText(SDL_Renderer *r, int x, int y, const char *text, SDL_Color col, int scale) {
    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
    int cx = x, cy = y;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') { cy += 8 * scale + 2; cx = x; continue; }
        int idx = *p - 0x20;
        if (idx < 0 || idx >= 95) idx = '?' - 0x20;
        for (int row = 0; row < 8; row++) {
            uint8_t bits = g_font8x8[idx][row];
            for (int col2 = 0; col2 < 8; col2++) {
                if (bits & (0x80 >> col2)) {
                    SDL_Rect px = {cx + col2 * scale, cy + row * scale, scale, scale};
                    SDL_RenderFillRect(r, &px);
                }
            }
        }
        cx += 8 * scale;
    }
}

int sdlTextWidth(const char *text, int scale) {
    int maxW = 0, w = 0;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') { if (w > maxW) maxW = w; w = 0; }
        else w += 8 * scale;
    }
    return w > maxW ? w : maxW;
}

void sdlDrawDoubleBorder(SDL_Renderer *r, int x, int y, int w, int h,
                         uint8_t rr, uint8_t gg, uint8_t bb) {
    // Outer border (3px)
    SDL_SetRenderDrawColor(r, rr, gg, bb, 255);
    for (int i = 0; i < 3; i++) {
        SDL_Rect rc = {x + i, y + i, w - i * 2, h - i * 2};
        SDL_RenderDrawRect(r, &rc);
    }
    // 2px gap (dark)
    SDL_SetRenderDrawColor(r, 10, 18, 10, 255);
    for (int i = 3; i < 5; i++) {
        SDL_Rect rc = {x + i, y + i, w - i * 2, h - i * 2};
        SDL_RenderDrawRect(r, &rc);
    }
    // Inner border (2px, slightly brighter)
    SDL_SetRenderDrawColor(r, rr + 20, gg + 20, bb + 20, 255);
    for (int i = 5; i < 7; i++) {
        SDL_Rect rc = {x + i, y + i, w - i * 2, h - i * 2};
        SDL_RenderDrawRect(r, &rc);
    }
}

void sdlRenderCodecFrame(SDL_Renderer *renderer, SDL_Window *window,
                         const VoxData &vox,
                         const std::map<std::string, SDL_Texture*> &faceTextures,
                         int activeTrack, int posMs, int totalMs,
                         const std::string &caption, int scanlineY,
                         int bankIndex,
                         int mouthFrame, bool eyeBlink,
                         float openAnim, bool paused) {
    int realW, realH;
    SDL_GetWindowSize(window, &realW, &realH);

    // Clear entire window to black (letterbox bars)
    SDL_RenderSetViewport(renderer, NULL);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    // Compute 4:3 viewport that fits within the window
    int viewW, viewH, viewX, viewY;
    if (realW * 3 > realH * 4) {
        viewH = realH;
        viewW = realH * 4 / 3;
    } else {
        viewW = realW;
        viewH = realW * 3 / 4;
    }
    viewX = (realW - viewW) / 2;
    viewY = (realH - viewH) / 2;
    SDL_Rect viewport = {viewX, viewY, viewW, viewH};
    SDL_RenderSetViewport(renderer, &viewport);

    int winW = viewW, winH = viewH;

    int marginX = winW / 12;
    int marginY = winH / 16;

    // Dark background
    SDL_SetRenderDrawColor(renderer, 6, 12, 6, 255);
    SDL_Rect bgRect = {0, 0, winW, winH};
    SDL_RenderFillRect(renderer, &bgRect);

    int codecH = (int)(winH * 0.58);

    int facePadY = 12;
    int border = 7;
    int faceH = codecH - facePadY * 2 - border * 2;
    int faceW = (int)(faceH * 52.0 / 89.0);
    int framedW = faceW + border * 2;
    int framedH = faceH + border * 2;

    std::string rightFace = "SNAKE";
    std::string leftFace;

    std::string activeSpeaker;
    if (activeTrack >= 1 && activeTrack <= (int)vox.charas.size())
        activeSpeaker = vox.charas[activeTrack - 1];

    if (!activeSpeaker.empty() && activeSpeaker != "SNAKE" && faceTextures.count(activeSpeaker))
        leftFace = activeSpeaker;

    if (leftFace.empty()) {
        for (auto &name : vox.charas) {
            if (name != "SNAKE" && faceTextures.count(name)) {
                leftFace = name;
                break;
            }
        }
    }

    bool hasTwoFaces = !leftFace.empty() && faceTextures.count(rightFace);
    bool leftIsActive = (leftFace == activeSpeaker);
    bool rightIsActive = (rightFace == activeSpeaker);

    struct FaceSlot { std::string name; bool active; };
    std::vector<FaceSlot> slots;
    if (hasTwoFaces) {
        slots.push_back({leftFace, leftIsActive});
        slots.push_back({rightFace, rightIsActive});
    } else if (faceTextures.count(rightFace)) {
        slots.push_back({rightFace, rightIsActive});
    } else if (!leftFace.empty()) {
        slots.push_back({leftFace, leftIsActive});
    }

    int numSlots = (int)slots.size();

    int innerW = winW - marginX * 2;
    int centerGap = (numSlots >= 2) ? innerW - framedW * 2 : 0;

    int faceBaseX = marginX;
    int faceBaseY = marginY + facePadY;

    for (int fi = 0; fi < numSlots; fi++) {
        auto it = faceTextures.find(slots[fi].name);
        if (it == faceTextures.end()) continue;

        bool isActive = slots[fi].active;
        int fx = (fi == 0) ? faceBaseX : faceBaseX + framedW + centerGap;
        int fy = faceBaseY;

        int visH = (int)(faceH * openAnim);
        if (visH < 1 && openAnim > 0) visH = 1;
        int visOffY = (faceH - visH) / 2;

        uint8_t br = isActive ? 50 : 25, bg = isActive ? 130 : 55, bb = isActive ? 70 : 30;
        sdlDrawDoubleBorder(renderer, fx, fy, framedW, framedH, br, bg, bb);

        SDL_SetRenderDrawColor(renderer, 4, 10, 4, 255);
        SDL_Rect fillRect = {fx + border, fy + border, faceW, faceH};
        SDL_RenderFillRect(renderer, &fillRect);

        if (visH <= 0) continue;

        int srcY = (int)(visOffY * 89.0 / faceH);
        int srcH = (int)(visH * 89.0 / faceH);
        if (srcH < 1) srcH = 1;
        SDL_Rect src = {0, srcY, 52, srcH};
        SDL_Rect dst = {fx + border, fy + border + visOffY, faceW, visH};
        SDL_Texture *tex = it->second;
        if (isActive)
            SDL_SetTextureColorMod(tex, 140, 255, 190);
        else
            SDL_SetTextureColorMod(tex, 55, 65, 55);
        SDL_RenderCopy(renderer, tex, &src, &dst);

        uint16_t faceCode = 0;
        {
            auto fc = g_activeFaceCode.find(slots[fi].name);
            if (fc != g_activeFaceCode.end()) faceCode = fc->second;
        }

        if (faceCode > 0) {
            double faceScale = (double)faceH / 89.0;
            int activeMouth = isActive ? mouthFrame : 0;
            SDL_Texture *mtex = nullptr;
            if (activeMouth == 1) {
                auto it2 = g_mouthClosedTextures.find(faceCode);
                if (it2 != g_mouthClosedTextures.end()) mtex = it2->second;
            } else if (activeMouth >= 2) {
                auto it2 = g_mouthOpenTextures.find(faceCode);
                if (it2 != g_mouthOpenTextures.end()) mtex = it2->second;
            }
            if (mtex) {
                auto mi = g_mouthOverlayInfo.find(faceCode);
                if (mi != g_mouthOverlayInfo.end()) {
                    int mx = fx + border + (int)(mi->second.x * faceScale);
                    int my = fy + border + (int)(mi->second.y * faceScale);
                    int mw = (int)(mi->second.width * faceScale);
                    int mh = (int)(mi->second.height * faceScale);
                    if (isActive)
                        SDL_SetTextureColorMod(mtex, 140, 255, 190);
                    else
                        SDL_SetTextureColorMod(mtex, 55, 65, 55);
                    SDL_Rect mdst = {mx, my, mw, mh};
                    SDL_RenderCopy(renderer, mtex, NULL, &mdst);
                }
            }
        }

        if (eyeBlink && isActive && faceCode > 0) {
            double faceScale = (double)faceH / 89.0;
            auto it2 = g_eyeBlinkTextures.find(faceCode);
            auto ei = g_eyeOverlayInfo.find(faceCode);
            if (it2 != g_eyeBlinkTextures.end() && ei != g_eyeOverlayInfo.end()) {
                int ex = fx + border + (int)(ei->second.x * faceScale);
                int ey = fy + border + (int)(ei->second.y * faceScale);
                int ew = (int)(ei->second.width * faceScale);
                int eh = (int)(ei->second.height * faceScale);
                SDL_Texture *etex = it2->second;
                SDL_SetTextureColorMod(etex, 140, 255, 190);
                SDL_Rect edst = {ex, ey, ew, eh};
                SDL_RenderCopy(renderer, etex, NULL, &edst);
            }
        }

        if (isActive) {
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_ADD);
            int bandH = faceH / 7;
            int stagger = (fi % 2) * (faceH / 3);
            for (int b = 0; b < 3; b++) {
                int bandPos = (scanlineY * 3 + stagger + b * faceH / 3) % faceH;
                for (int dy = 0; dy < bandH; dy++) {
                    int alpha = (int)(30.0 * (1.0 - (double)dy / bandH));
                    SDL_SetRenderDrawColor(renderer, 40, 120, 60, alpha);
                    SDL_Rect line = {fx + border, fy + border + bandPos + dy, faceW, 1};
                    SDL_RenderFillRect(renderer, &line);
                }
            }
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        }

        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, isActive ? 35 : 55);
        for (int y = 0; y < faceH; y += 2) {
            SDL_Rect line = {fx + border, fy + border + y, faceW, 1};
            SDL_RenderFillRect(renderer, &line);
        }
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
    }

    // Frequency display panel
    if (numSlots >= 2 && centerGap > 40) {
        int freqX = faceBaseX + framedW + 12;
        int freqW = centerGap - 24;
        int freqCenterY = faceBaseY + framedH / 2;

        int pttW = sdlTextWidth("PTT", 2);
        sdlDrawText(renderer, freqX + (freqW - pttW) / 2, freqCenterY - 55,
                    "PTT", {70, 140, 85, 255}, 2);

        int panH = 50;
        int panY = freqCenterY - panH / 2;
        SDL_SetRenderDrawColor(renderer, 8, 18, 10, 255);
        SDL_Rect freqBg = {freqX, panY, freqW, panH};
        SDL_RenderFillRect(renderer, &freqBg);
        SDL_SetRenderDrawColor(renderer, 35, 80, 45, 255);
        SDL_RenderDrawRect(renderer, &freqBg);
        SDL_Rect freqBg2 = {freqX + 1, panY + 1, freqW - 2, panH - 2};
        SDL_SetRenderDrawColor(renderer, 20, 50, 28, 255);
        SDL_RenderDrawRect(renderer, &freqBg2);

        auto getFreq = [&]() -> const char* {
            for (auto &name : vox.charas) {
                if (name == "CAMPBELL") return "140.85";
                if (name == "MEYLING") return "140.96";
                if (name == "OTACON") return "141.12";
                if (name == "MILLER") return "140.15";
                if (name == "NASTASHA") return "141.80";
                if (name == "NAOMI") return "140.48";
                if (name == "MERYL") return "140.25";
                if (name == "WOLF") return "140.48";
                if (name == "NINJA") return "140.85";
                if (name == "JIMHOUSEMA") return "141.52";
                if (name == "LIQUID") return "140.85";
            }
            return "140.85";
        };
        char freqStr[16];
        snprintf(freqStr, sizeof(freqStr), "%s", getFreq());
        int freqTW = sdlTextWidth(freqStr, 3);
        sdlDrawText(renderer, freqX + (freqW - freqTW) / 2, panY + (panH - 24) / 2,
                    freqStr, {170, 240, 190, 255}, 3);

        sdlDrawText(renderer, freqX + 6, panY + (panH - 16) / 2, "<", {50, 100, 60, 255}, 2);
        sdlDrawText(renderer, freqX + freqW - 22, panY + (panH - 16) / 2, ">", {50, 100, 60, 255}, 2);

        int memW = sdlTextWidth("MEMORY", 2);
        sdlDrawText(renderer, freqX + (freqW - memW) / 2, freqCenterY + panH / 2 + 8,
                    "MEMORY", {55, 110, 65, 255}, 2);

        int barY = freqCenterY + panH / 2 + 30;
        SDL_SetRenderDrawColor(renderer, 20, 40, 25, 255);
        SDL_Rect barBg = {freqX + 4, barY, freqW - 8, 3};
        SDL_RenderFillRect(renderer, &barBg);
        int filled = totalMs > 0 ? (int)((double)posMs / totalMs * (freqW - 8)) : 0;
        SDL_SetRenderDrawColor(renderer, 70, 180, 100, 255);
        SDL_Rect barFill = {freqX + 4, barY, filled, 3};
        SDL_RenderFillRect(renderer, &barFill);
    }

    // Horizontal divider
    int dividerY = marginY + codecH;
    SDL_SetRenderDrawColor(renderer, 25, 50, 30, 255);
    SDL_Rect divider = {marginX, dividerY, innerW, 2};
    SDL_RenderFillRect(renderer, &divider);

    // Subtitle area
    int textPadX = marginX + 20;
    int textY = dividerY + 24;
    int textAreaW = winW - textPadX * 2;

    if (!caption.empty()) {
        std::string displayText = caption;
        for (auto &c : displayText) if (c == '\n') c = ' ';

        int charW = 16;
        int maxChars = textAreaW / charW;
        std::string wrapped;
        int lineLen = 0;
        std::string word;
        for (size_t i = 0; i <= displayText.size(); i++) {
            char ch = (i < displayText.size()) ? displayText[i] : ' ';
            if (ch == ' ' || i == displayText.size()) {
                if (lineLen + (int)word.size() > maxChars && lineLen > 0) {
                    wrapped += '\n';
                    lineLen = 0;
                }
                if (lineLen > 0) { wrapped += ' '; lineLen++; }
                wrapped += word;
                lineLen += word.size();
                word.clear();
            } else {
                word += ch;
            }
        }

        sdlDrawText(renderer, textPadX, textY, wrapped.c_str(), {210, 230, 215, 255}, 2);
    }

    // Bottom bar
    {
        int barY = winH - 16;
        int barX = marginX;
        int barW = winW - marginX * 2;

        SDL_SetRenderDrawColor(renderer, 20, 40, 25, 255);
        SDL_Rect barBg = {barX, barY, barW, 4};
        SDL_RenderFillRect(renderer, &barBg);

        int filled = totalMs > 0 ? (int)((double)posMs / totalMs * barW) : 0;
        SDL_SetRenderDrawColor(renderer, 70, 180, 100, 255);
        SDL_Rect barFill = {barX, barY, filled, 4};
        SDL_RenderFillRect(renderer, &barFill);

        char timeBuf[32];
        snprintf(timeBuf, sizeof(timeBuf), "%d:%02d / %d:%02d",
                 posMs / 60000, (posMs / 1000) % 60,
                 totalMs / 60000, (totalMs / 1000) % 60);
        sdlDrawText(renderer, barX, barY - 12, timeBuf, {50, 100, 60, 255}, 1);

        if (paused) {
            sdlDrawText(renderer, barX + barW / 2 - 24, barY - 12, "PAUSED", {200, 200, 80, 255}, 1);
        }

        if (bankIndex >= 0) {
            char bankLabel[32];
            snprintf(bankLabel, sizeof(bankLabel), "Bank %d", bankIndex);
            int labelW = sdlTextWidth(bankLabel, 1);
            sdlDrawText(renderer, barX + barW - labelW, barY - 12, bankLabel, {50, 100, 60, 255}, 1);
        }
    }

    SDL_RenderSetViewport(renderer, NULL);
    SDL_RenderPresent(renderer);
}
