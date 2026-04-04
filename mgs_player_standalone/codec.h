#ifndef CODEC_H
#define CODEC_H

#include <SDL.h>
#include <cstdint>
#include <string>
#include <map>

struct VoxData;

// Bitmap font
extern const uint8_t g_font8x8[95][8];

void sdlDrawText(SDL_Renderer *r, int x, int y, const char *text, SDL_Color col, int scale = 2);
int sdlTextWidth(const char *text, int scale = 2);
void sdlDrawDoubleBorder(SDL_Renderer *r, int x, int y, int w, int h,
                         uint8_t rr, uint8_t gg, uint8_t bb);

void sdlRenderCodecFrame(SDL_Renderer *renderer, SDL_Window *window,
                         const VoxData &vox,
                         const std::map<std::string, SDL_Texture*> &faceTextures,
                         int activeTrack, int posMs, int totalMs,
                         const std::string &caption, int scanlineY,
                         int bankIndex = -1,
                         int mouthFrame = 0, bool eyeBlink = false,
                         float openAnim = 1.0f, bool paused = false);

#endif // CODEC_H
