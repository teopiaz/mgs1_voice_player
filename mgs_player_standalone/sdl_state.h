#ifndef SDL_STATE_H
#define SDL_STATE_H

#include <SDL.h>
#include <string>
#include <map>

struct FaceSprite;

extern SDL_Window   *g_window;
extern SDL_Renderer *g_renderer;
extern std::map<std::string, SDL_Texture*> g_faceTextures;

void initSDL();
void initFaceTextures();
void initMouthTextures();
void cleanupSDL();

SDL_Texture* createOverlayTexture(const FaceSprite &sp);

#endif // SDL_STATE_H
