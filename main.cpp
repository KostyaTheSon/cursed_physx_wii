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
    bool renderMenu = false;
    int ppmW = 3840, ppmH = 2160;

    while (true) {
        WPAD_ScanPads();
        u32 pressed = WPAD_ButtonsDown(0);
        u32 held    = WPAD_ButtonsHeld(0);
        if (pressed & WPAD_BUTTON_HOME) break;

        if (pressed & WPAD_BUTTON_B) tevFluidToggleVisualizer();
        if (pressed & WPAD_BUTTON_2) tevFluidToggleHud();
        if (pressed & WPAD_BUTTON_1) {
            renderMenu = !renderMenu;
            AESND_Pause(renderMenu);
            if (!renderMenu) {
                s_audioStartTick = gettime() - millisecs_to_ticks(((u64)simFrame * 1000ULL) / 60ULL);
            }
        }

        if (renderMenu) {
            if (pressed & WPAD_BUTTON_LEFT)  { ppmW -= 640; if (ppmW < 640) ppmW = 640; }
            if (pressed & WPAD_BUTTON_RIGHT) { ppmW += 640; if (ppmW > 15360) ppmW = 15360; }
            if (pressed & WPAD_BUTTON_DOWN)  { ppmH -= 480; if (ppmH < 480) ppmH = 480; }
            if (pressed & WPAD_BUTTON_UP)    { ppmH += 480; if (ppmH > 11520) ppmH = 11520; }
            if (pressed & WPAD_BUTTON_A) {
                renderSystemExportPPM(view, ppmW, ppmH, shotIdx);
                renderMenu = false;
                AESND_Pause(false);
                s_audioStartTick = gettime() - millisecs_to_ticks(((u64)simFrame * 1000ULL) / 60ULL);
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
            snprintf(rmsg, sizeof(rmsg), "PPM RENDER: %dX%d  DPAD: RES  A: SAVE  1: BACK", ppmW, ppmH);
            tevFluidDrawHudText(rmsg, 24.0f, 24.0f, 2.0f, 120, 220, 90);
        }

        gxVideoSwapBuffers();
    }

    AESND_Pause(true);
    WPAD_Shutdown();
    return 0;
}
