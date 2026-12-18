#include <cmath>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <wiiuse/wpad.h>
#include <aesndlib.h>
#include <cstdint>
#include "gx_video.h"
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

    // Align start address up to 32 bytes and trim size down to 32 bytes (zero extra RAM used!)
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
    WPAD_Init();
    initAudio();

    tevFluidReset();
    playFluidSfx();

    guVector cam  = { 2.4f, 2.3f, 2.9f };
    guVector up   = { 0.0f, 1.0f, 0.0f };
    guVector look = { 0.0f, 0.25f, 0.0f };
    Mtx view;
    guLookAt(view, &cam, &up, &look);

    int simFrame = 0;

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    float camYaw   = -0.72f;
    float camHeight = 2.35f;
    float camDist   = 3.25f;
    while (true) {
        WPAD_ScanPads();
        u32 pressed = WPAD_ButtonsDown(0);
        if (pressed & WPAD_BUTTON_HOME) break;
        if (pressed & (WPAD_BUTTON_B | WPAD_BUTTON_1)) tevFluidToggleVisualizer();
        if (pressed & WPAD_BUTTON_2) tevFluidToggleHud();
        if (pressed & WPAD_BUTTON_A) {
            tevFluidReset();
            simFrame = 0;
            playFluidSfx();
        }

        u64 elapsedMs = ticks_to_millisecs(gettime() - s_audioStartTick);
        int targetFrame = (int)((elapsedMs * 60ULL) / 1000ULL);

        // Step at most ONCE per render frame so tev_fluid buffers never overflow!
        if (simFrame <= targetFrame) {
            tevFluidStep(simFrame++);
            tevFluidUpdateTEV();
        }
        u32 held = WPAD_ButtonsHeld(0);
        if (held & WPAD_BUTTON_LEFT)  camYaw -= 0.03f;
        if (held & WPAD_BUTTON_RIGHT) camYaw += 0.03f;
        if (held & WPAD_BUTTON_UP)    camHeight += 0.03f;
        if (held & WPAD_BUTTON_DOWN)  camHeight -= 0.03f;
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
        gxVideoSet3D(view);
        sceneDrawBasin(view);
        sceneDrawSphere(view, -0.17f, 1.38f, 0.0f, 0.40f);
        sceneDrawSphere(view,  0.17f, 1.38f, 0.0f, 0.40f);
        sceneDrawPoolSurface(view, tevFluidGetPoolHeight());
        tevFluidDraw(view);

        gxVideoSwapBuffers();
    }

    AESND_Pause(true);
    WPAD_Shutdown();
    return 0;
}
