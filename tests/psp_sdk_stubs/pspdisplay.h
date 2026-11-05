#ifndef TEST_PSPDISPLAY_H
#define TEST_PSPDISPLAY_H
#define PSP_DISPLAY_MODE_LCD 0
#define PSP_DISPLAY_SETBUF_NEXTVSYNC 1
#define PSP_DISPLAY_SETBUF_IMMEDIATE 0
#define PSP_DISPLAY_PIXEL_FORMAT_565 0
int sceDisplaySetMode(int mode, int width, int height);
int sceDisplayGetVcount(void);
int sceDisplayWaitVblankStart(void);
int sceDisplaySetFrameBuf(void *topaddr, int bufferwidth, int pixelformat, int sync);
#endif
