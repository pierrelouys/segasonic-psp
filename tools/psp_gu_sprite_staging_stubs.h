#ifndef PSP_GU_SPRITE_STAGING_STUBS_H
#define PSP_GU_SPRITE_STAGING_STUBS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture SDL_Texture;
typedef struct SDL_Rect { int x, y, w, h; } SDL_Rect;
typedef uint8_t Uint8;
#define SDL_PIXELFORMAT_ABGR1555 1
#define SDL_PIXELFORMAT_BGR565 2
#define SDL_TEXTUREACCESS_STREAMING 1
#define SDL_TEXTUREACCESS_TARGET 2
#define SDL_BLENDMODE_BLEND 1
#define SDL_BLENDMODE_NONE 0
#define SDL_ScaleModeNearest 0
SDL_Texture *SDL_CreateTexture(SDL_Renderer *, int, int, int, int);
void SDL_DestroyTexture(SDL_Texture *);
int SDL_SetTextureScaleMode(SDL_Texture *, int);
int SDL_SetTextureBlendMode(SDL_Texture *, int);
int SDL_LockTexture(SDL_Texture *, const SDL_Rect *, void **, int *);
void SDL_UnlockTexture(SDL_Texture *);
void *SDL_malloc(size_t);
void SDL_free(void *);
void *SDL_realloc(void *, size_t);
const char *SDL_GetError(void);
int SDL_SetTextureAlphaMod(SDL_Texture *, Uint8);
int SDL_SetRenderTarget(SDL_Renderer *, SDL_Texture *);
void SDL_RenderSetViewport(SDL_Renderer *, const SDL_Rect *);
void SDL_RenderSetClipRect(SDL_Renderer *, const SDL_Rect *);
int SDL_SetRenderDrawColor(SDL_Renderer *, Uint8, Uint8, Uint8, Uint8);
int SDL_RenderClear(SDL_Renderer *);
int SDL_RenderCopy(SDL_Renderer *, SDL_Texture *, const SDL_Rect *, const SDL_Rect *);
#endif
