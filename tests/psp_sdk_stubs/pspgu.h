#ifndef TEST_PSPGU_H
#define TEST_PSPGU_H
#define GU_PSM_5650 0
#define GU_DIRECT 0
#define GU_SCISSOR_TEST 2
#define GU_DEPTH_TEST 1
#define GU_TEXTURE_2D 9
#define GU_BLEND 4
#define GU_COLOR_BUFFER_BIT 1
#define GU_TRUE 1
#define GU_FALSE 0
#define GU_SPRITES 6
#define GU_TEXTURE_32BITF 0x00000003
#define GU_VERTEX_32BITF 0x00000180
#define GU_TRANSFORM_2D 0x00800000
#define GU_NEAREST 0
#define GU_CLAMP 1
#define GU_TFX_REPLACE 3
#define GU_TCC_RGB 0
int sceGuInit(void);
int guGetInit(void);
int sceGuTerm(void);
int sceGuStart(int type, void *list);
int sceGuFinish(void);
int sceGuSync(int mode, int what);
void sceGuDrawBuffer(int psm, void *buffer, int stride);
void sceGuDrawBufferList(int psm, void *buffer, int stride);
void sceGuDispBuffer(int width, int height, void *buffer, int stride);
void sceGuOffset(unsigned int x, unsigned int y);
void sceGuViewport(int x, int y, int width, int height);
void sceGuScissor(int x, int y, int width, int height);
void sceGuEnable(int state);
void sceGuDisable(int state);
void sceGuClearColor(unsigned int color);
void sceGuClear(int flags);
void *sceGuSwapBuffers(void);
int sceGuDisplay(int state);
void guSwapBuffersBehaviour(int behaviour);
void *guGetStaticVramBuffer(unsigned int width, unsigned int height, unsigned int psm);
void sceGuTexMode(int tpsm, int maxmips, int mc, int swizzle);
void sceGuTexImage(int mipmap, int width, int height, int tbw, const void *tbp);
void sceGuTexFilter(int min, int mag);
void sceGuTexWrap(int u, int v);
void sceGuTexFunc(int tfx, int tcc);
void sceGuTexFlush(void);
void sceGuDrawArray(int prim, int vtype, int count, const void *indices, const void *vertices);
#endif
