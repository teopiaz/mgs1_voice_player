#include "sdl_state.h"
#include "face.h"

SDL_Window   *g_window   = nullptr;
SDL_Renderer *g_renderer = nullptr;
std::map<std::string, SDL_Texture*> g_faceTextures;

void initSDL() {
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    g_window = SDL_CreateWindow("MGS1 Voice Player",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        768, 576, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    g_renderer = SDL_CreateRenderer(g_window, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
}

void initFaceTextures() {
    for (auto &[name, img] : g_faces) {
        SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
            (void*)img.pixels.data(), img.width, img.height,
            24, img.width * 3, 0x0000FF, 0x00FF00, 0xFF0000, 0);
        if (surf) {
            SDL_Texture *tex = SDL_CreateTextureFromSurface(g_renderer, surf);
            SDL_FreeSurface(surf);
            if (tex) {
                SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
                g_faceTextures[name] = tex;
            }
        }
    }
}

SDL_Texture* createOverlayTexture(const FaceSprite &sp) {
    if (sp.width <= 0 || sp.height <= 0 ||
        (int)sp.pixels.size() < sp.width * sp.height * 3) return nullptr;
    SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
        (void*)sp.pixels.data(), sp.width, sp.height,
        24, sp.width * 3, 0x0000FF, 0x00FF00, 0xFF0000, 0);
    if (!surf) return nullptr;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(g_renderer, surf);
    SDL_FreeSurface(surf);
    if (tex) SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
    return tex;
}

void initMouthTextures() {
    for (auto &gf : g_gameFaces) {
        if (gf.mappedName.empty()) continue;
        uint16_t code = gf.code;

        if (auto *tex = createOverlayTexture(gf.mouth1)) {
            g_mouthOpenTextures[code] = tex;
            g_mouthOverlayInfo[code] = {gf.mouth1.x, gf.mouth1.y,
                                         gf.mouth1.width, gf.mouth1.height};
        }
        if (auto *tex = createOverlayTexture(gf.mouth0))
            g_mouthClosedTextures[code] = tex;

        if (auto *tex = createOverlayTexture(gf.eyes1)) {
            g_eyeBlinkTextures[code] = tex;
            g_eyeOverlayInfo[code] = {gf.eyes1.x, gf.eyes1.y,
                                       gf.eyes1.width, gf.eyes1.height};
        }
    }
}

void cleanupSDL() {
    for (auto &[name, tex] : g_faceTextures) SDL_DestroyTexture(tex);
    g_faceTextures.clear();
    for (auto &[name, tex] : g_mouthOpenTextures) SDL_DestroyTexture(tex);
    g_mouthOpenTextures.clear();
    for (auto &[name, tex] : g_mouthClosedTextures) SDL_DestroyTexture(tex);
    g_mouthClosedTextures.clear();
    for (auto &[name, tex] : g_eyeBlinkTextures) SDL_DestroyTexture(tex);
    g_eyeBlinkTextures.clear();
    if (g_renderer) SDL_DestroyRenderer(g_renderer);
    if (g_window) SDL_DestroyWindow(g_window);
    SDL_Quit();
}
