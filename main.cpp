#include <cstring>
#include <cmath>
#include <cstdio>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <aesndlib.h>
#include <cstdint>
#include "gx_video.h"
#include "render_system.h"
#include "tev_fluid.h"
#include "scene_models.h"
#include "fluid_sfx_bin.h"

static AESNDPB* s_fluidVoice = nullptr;
static const void* s_pcmPtr = nullptr;
static u32 s_pcmSize = 0;
static u64 s_audioStartTick = 0;

static void initAudio() {
    AESND_Init();
    AESND_Pause(false);
    s_fluidVoice = AESND_AllocateVoice(nullptr);

    uintptr_t rawAddr = (uintptr_t)fluid_sfx_bin;
    uintptr_t alignedAddr = (rawAddr + 31u) & ~31u;
    u32 offset = (u32)(alignedAddr - rawAddr);

    if (fluid_sfx_bin_size > offset) {
        s_pcmPtr = (const void*)alignedAddr;
        s_pcmSize = (fluid_sfx_bin_size - offset) & ~31u;
        DCFlushRange((void*)s_pcmPtr, s_pcmSize);
    }
}

static void playFluidSfx() {
    if (!s_fluidVoice || !s_pcmPtr || s_pcmSize == 0) return;
    AESND_SetVoiceStop(s_fluidVoice, true);
    AESND_SetVoiceVolume(s_fluidVoice, 255, 255);
    AESND_PlayVoice(s_fluidVoice, VOICE_MONO16, s_pcmPtr, s_pcmSize, 48000, 0, false);
    VIDEO_WaitVSync();
    VIDEO_WaitVSync();
    s_audioStartTick = gettime();
}

int main() {
    gxVideoInit();
    renderSystemInit();
    WPAD_Init();
    initAudio();

    tevFluidReset();
    playFluidSfx();

    Mtx view;
    int simFrame = 0;
    int shotIdx = 1;
    float camYaw    = -0.72f;
    float camHeight = 2.35f;
    float camDist   = 3.25f;
    bool renderMenu = false, storageMenu = false;
    StorageDevice storages[8];
    int storageCount = 0, storageSel = 0;
    int ppmW = 3840, ppmH = 2160;
    int resDigitIdx = 2; // 0..4 = W digits (10000..1), 5..9 = H digits (10000..1)

    while (true) {
        WPAD_ScanPads();
        u32 pressed = WPAD_ButtonsDown(0);
        u32 held    = WPAD_ButtonsHeld(0);
        if (pressed & WPAD_BUTTON_HOME) break;

        if (pressed & WPAD_BUTTON_B) tevFluidToggleVisualizer();
        if (pressed & WPAD_BUTTON_2) tevFluidToggleHud();
        if (pressed & WPAD_BUTTON_1) {
            if (storageMenu) {
                storageMenu = false;
            } else {
                renderMenu = !renderMenu;
                if (renderMenu) {
                    storageCount = renderSystemScanStorages(storages, 8);
                    if (storageSel >= storageCount) storageSel = 0;
                }
                AESND_Pause(renderMenu);
                if (!renderMenu) {
                    s_audioStartTick = gettime() - millisecs_to_ticks(((u64)simFrame * 1000ULL) / 60ULL);
                }
            }
        }

        if (renderMenu) {
            if (storageMenu) {
                if (pressed & (WPAD_BUTTON_LEFT | WPAD_BUTTON_UP)) storageSel = (storageSel + storageCount - 1) % storageCount;
                if (pressed & (WPAD_BUTTON_RIGHT | WPAD_BUTTON_DOWN)) storageSel = (storageSel + 1) % storageCount;
                if (pressed & WPAD_BUTTON_A) {
                    renderSystemExportTGA(view, ppmW, ppmH, shotIdx, storages[storageSel].root);
                    storageMenu = false;
                    renderMenu = false;
                    AESND_Pause(false);
                    s_audioStartTick = gettime() - millisecs_to_ticks(((u64)simFrame * 1000ULL) / 60ULL);
                }
            } else {
                if (pressed & WPAD_BUTTON_LEFT)  { resDigitIdx = (resDigitIdx + 9) % 10; }
                if (pressed & WPAD_BUTTON_RIGHT) { resDigitIdx = (resDigitIdx + 1) % 10; }
                if (pressed & (WPAD_BUTTON_UP | WPAD_BUTTON_DOWN)) {
                    static const int pow10[5] = { 10000, 1000, 100, 10, 1 };
                    int step = pow10[resDigitIdx % 5];
                    if (pressed & WPAD_BUTTON_DOWN) step = -step;
                    if (resDigitIdx < 5) {
                        ppmW += step;
                        if (ppmW < 1) ppmW = 1;
                        if (ppmW > 15360) ppmW = 15360;
                    } else {
                        ppmH += step;
                        if (ppmH < 1) ppmH = 1;
                        if (ppmH > 11520) ppmH = 11520;
                    }
                }
                if (pressed & WPAD_BUTTON_A) {
                    storageCount = renderSystemScanStorages(storages, 8);
                    if (storageSel >= storageCount) storageSel = 0;
                    if (storageCount >= 2) {
                        storageMenu = true;
                    } else {
                        const char* root = (storageCount == 1) ? storages[0].root : "sd:/";
                        renderSystemExportTGA(view, ppmW, ppmH, shotIdx, root);
                        renderMenu = false;
                        AESND_Pause(false);
                        s_audioStartTick = gettime() - millisecs_to_ticks(((u64)simFrame * 1000ULL) / 60ULL);
                    }
                }
            }
        } else {
            if (pressed & WPAD_BUTTON_A) {
                tevFluidReset();
                simFrame = 0;
                playFluidSfx();
            }

            u64 elapsedMs = ticks_to_millisecs(gettime() - s_audioStartTick);
            int targetFrame = (int)((elapsedMs * 60ULL) / 1000ULL);
            if (simFrame <= targetFrame) {
                tevFluidStep(simFrame++);
                tevFluidUpdateTEV();
            }

            if (held & WPAD_BUTTON_LEFT)  camYaw -= 0.03f;
            if (held & WPAD_BUTTON_RIGHT) camYaw += 0.03f;
            if (held & WPAD_BUTTON_UP)    camHeight += 0.03f;
            if (held & WPAD_BUTTON_DOWN)  camHeight -= 0.03f;
        }

        if (held & WPAD_BUTTON_PLUS)  camDist -= 0.04f;
        if (held & WPAD_BUTTON_MINUS) camDist += 0.04f;
        if (camHeight < 0.4f) camHeight = 0.4f;
        if (camHeight > 4.5f) camHeight = 4.5f;
        if (camDist < 1.6f)   camDist = 1.6f;
        if (camDist > 6.0f)   camDist = 6.0f;

        guVector camPos = { sinf(camYaw) * camDist, camHeight, cosf(camYaw) * camDist };
        guVector camUp  = { 0.0f, 1.0f, 0.0f };
        guVector camTgt = { 0.0f, 0.25f, 0.0f };
        guLookAt(view, &camPos, &camUp, &camTgt);

        renderSystemSet3D(view);
        sceneDrawBasin(view);
        renderSystemSet3D(view);
        sceneDrawSphere(view, -0.17f, 1.38f, 0.0f, 0.40f);
        sceneDrawSphere(view,  0.17f, 1.38f, 0.0f, 0.40f);

        bool prevHud = tevFluidGetHud();
        if (renderMenu) tevFluidSetHud(false);
        tevFluidDraw(view);
        if (renderMenu) {
            tevFluidSetHud(prevHud);
            char rmsg[80];
            if (storageMenu && storageCount >= 2) {
                snprintf(rmsg, sizeof(rmsg), "FOUND %d STORAGES! <%s> L/R: PICK A: SAVE 1: BACK", storageCount, storages[storageSel].label);
            } else {
                const char* devName = (storageCount > 0) ? storages[storageSel].label : "NO STORAGE";
                char wStr[16], hStr[16];
                int wNeedDigits = (resDigitIdx < 5) ? (5 - resDigitIdx) : 1;
                int hNeedDigits = (resDigitIdx >= 5) ? (10 - resDigitIdx) : 1;

                char wTmp[16], hTmp[16];
                snprintf(wTmp, sizeof(wTmp), "%d", ppmW);
                snprintf(hTmp, sizeof(hTmp), "%d", ppmH);
                int wDigitsShown = ((int)strlen(wTmp) > wNeedDigits) ? (int)strlen(wTmp) : wNeedDigits;
                int hDigitsShown = ((int)strlen(hTmp) > hNeedDigits) ? (int)strlen(hTmp) : hNeedDigits;

                snprintf(wStr, sizeof(wStr), "%0*d", wDigitsShown, ppmW);
                snprintf(hStr, sizeof(hStr), "%0*d", hDigitsShown, ppmH);

                int arrowCharIdx = 5; // "TGA: "
                if (resDigitIdx < 5) {
                    int posFromRight = 4 - resDigitIdx;
                    arrowCharIdx += (wDigitsShown - 1 - posFromRight);
                } else {
                    int posFromRight = 9 - resDigitIdx;
                    arrowCharIdx += wDigitsShown + 1 + (hDigitsShown - 1 - posFromRight);
                }

                // Draw crisp pixel-art down-arrow directly above the active digit (char advance = 6 * scale = 12px)
                float ax = 24.0f + (float)arrowCharIdx * 12.0f + 5.0f;
                float ay = 14.0f;
                renderSystemSet2D(640.0f, 480.0f);
                GX_SetTevColor(GX_TEVREG0, (GXColor){255, 220, 90, 255});
                GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0);
                GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GX_Begin(GX_QUADS, GX_VTXFMT0, 12);
                // Vertical stem (2x6)
                GX_Position3f32(ax - 1.0f, ay,        0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax + 1.0f, ay,        0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax + 1.0f, ay + 6.0f, 0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax - 1.0f, ay + 6.0f, 0.0f); GX_Normal3f32(0,0,1);
                // Arrowhead top bar (6x2)
                GX_Position3f32(ax - 3.0f, ay + 6.0f, 0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax + 3.0f, ay + 6.0f, 0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax + 3.0f, ay + 8.0f, 0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax - 3.0f, ay + 8.0f, 0.0f); GX_Normal3f32(0,0,1);
                // Arrowhead tip (2x2)
                GX_Position3f32(ax - 1.0f, ay + 8.0f,  0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax + 1.0f, ay + 8.0f,  0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax + 1.0f, ay + 10.0f, 0.0f); GX_Normal3f32(0,0,1);
                GX_Position3f32(ax - 1.0f, ay + 10.0f, 0.0f); GX_Normal3f32(0,0,1);
                GX_End();

                snprintf(rmsg, sizeof(rmsg), "TGA: %sX%s  %s  L/R:DIGIT U/D:VAL A:SAVE", wStr, hStr, devName);
            }
            tevFluidDrawHudText(rmsg, 24.0f, 28.0f, 2.0f, 120, 220, 90);
        }

        gxVideoSwapBuffers();
    }

    AESND_Pause(true);
    WPAD_Shutdown();
    return 0;
}
