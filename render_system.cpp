#include "render_system.h"
#include "gx_video.h"
#include "scene_models.h"
#include "tev_fluid.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <fat.h>
#include <malloc.h>

static bool  s_fatMounted = false;
static u8*   s_tileDMA    = nullptr; // 640x480x4 in fast MEM1 scratchpad (32-byte aligned)
static u8*   s_rowStrip   = nullptr; // 15360x472x3 in MEM2 (~21.7 MB)
static char* s_ioBuf      = nullptr; // 2 MB stdio buffer in MEM2

void renderSystemInit() {
    s_fatMounted = fatInitDefault();
    u32 dmaBytes   = 640u * 480u * 4u;
    s_tileDMA = (u8*)memalign(32, dmaBytes);

    void* lo = SYS_GetArena2Lo();
    uintptr_t aligned = ((uintptr_t)lo + 31u) & ~31u;
    u32 stripBytes = 15360u * 472u * 3u;
    u32 ioBytes    = 2u * 1024u * 1024u;
    if ((uintptr_t)SYS_GetArena2Hi() > aligned + stripBytes + ioBytes + 1024u) {
        s_rowStrip = (u8*)aligned;
        s_ioBuf    = (char*)(aligned + stripBytes);
        SYS_SetArena2Lo((void*)(aligned + stripBytes + ioBytes));
    }
}

void renderSystemSet3D(Mtx view) {
    gxVideoSet3D(view);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_LoadPosMtxImm(view, GX_PNMTX0);
    GX_LoadNrmMtxImm(view, GX_PNMTX0);

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);

    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
}

void renderSystemSet2D(float width, float height) {
    GX_SetViewport(0.0f, 0.0f, width, height, 0.0f, 1.0f);
    GX_SetScissor(0, 0, (u32)width, (u32)height);

    Mtx44 ortho;
    guOrtho(ortho, 0.0f, height, 0.0f, width, -1.0f, 1.0f);
    GX_LoadProjectionMtx(ortho, GX_ORTHOGRAPHIC);

    Mtx id;
    guMtxIdentity(id);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_LoadPosMtxImm(id, GX_PNMTX0);

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);

    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
}

bool renderSystemExportPPM(Mtx view, int outW, int outH, int& shotIdx) {
    if (!s_fatMounted) s_fatMounted = fatInitDefault();
    if (!s_fatMounted || !s_tileDMA || !s_rowStrip) return false;

    char path[64];
    snprintf(path, sizeof(path), "sd:/physx_%dx%d_%02d.ppm", outW, outH, shotIdx++);
    FILE* fp = fopen(path, "wb");
    if (!fp) return false;
    if (s_ioBuf) setvbuf(fp, s_ioBuf, _IOFBF, 2u * 1024u * 1024u);

    fprintf(fp, "P6\n%d %d\n255\n", outW, outH);

    constexpr int PAD = 4;
    constexpr int STEP_W = 640 - PAD * 2; // 632 inner pixels per tile
    constexpr int STEP_H = 480 - PAD * 2; // 472 inner pixels per tile (625 tiles total)
    int tilesX = (outW + STEP_W - 1) / STEP_W;
    int tilesY = (outH + STEP_H - 1) / STEP_H;
    int totalTiles = tilesX * tilesY;

    const float nearZ = 0.1f, farZ = 100.0f;
    const float fullTop = nearZ * tanf(45.0f * 0.5f * 3.14159265f / 180.0f);
    const float fullRight = fullTop * gxVideoGetAspect();

    for (int ty = 0; ty < tilesY; ++ty) {
        int yStart = ty * STEP_H;
        int tileH = (outH - yStart > STEP_H) ? STEP_H : (outH - yStart);

        for (int tx = 0; tx < tilesX; ++tx) {
            int xStart = tx * STEP_W;
            int tileW = (outW - xStart > STEP_W) ? STEP_W : (outW - xStart);

            // Update TV progress once per strip row (avoids 2,000+ VSync stalls)
            if (tx == 0) {
                renderSystemSet3D(view);
                char msg[80];
                snprintf(msg, sizeof(msg), "RENDERING %dX%d ROW %d/%d", outW, outH, ty + 1, tilesY);
                tevFluidDrawHudText(msg, 24.0f, 24.0f, 2.0f, 120, 220, 90);
                gxVideoSwapBuffers();
            }

            // Render full 640x480 EFB with a 4-pixel guard margin around [xStart..xStart+STEP_W, yStart..yStart+STEP_H]
            renderSystemSet3D(view);
            float u0 = (float)(xStart - PAD) / (float)outW;
            float u1 = (float)(xStart - PAD + 640) / (float)outW;
            float v0 = (float)(yStart - PAD) / (float)outH;
            float v1 = (float)(yStart - PAD + 480) / (float)outH;

            Mtx44 subProj;
            guFrustum(subProj,
                      fullTop * (1.0f - 2.0f * v0),
                      fullTop * (1.0f - 2.0f * v1),
                      fullRight * (2.0f * u0 - 1.0f),
                      fullRight * (2.0f * u1 - 1.0f),
                      nearZ, farZ);
            GX_LoadProjectionMtx(subProj, GX_PERSPECTIVE);

            sceneDrawBasin(view);
            renderSystemSet3D(view);
            GX_LoadProjectionMtx(subProj, GX_PERSPECTIVE);
            sceneDrawSphere(view, -0.17f, 1.38f, 0.0f, 0.40f);
            sceneDrawSphere(view,  0.17f, 1.38f, 0.0f, 0.40f);

            bool oldHud = tevFluidGetHud();
            tevFluidSetHud(false);
            tevFluidDraw(view);
            tevFluidSetHud(oldHud);

            GX_SetTexCopySrc(0, 0, 640, 480);
            GX_SetTexCopyDst(640, 480, GX_TF_RGBA8, GX_FALSE);
            GX_CopyTex(s_tileDMA, GX_TRUE);
            GX_PixModeSync();
            GX_DrawDone();
            DCInvalidateRange(s_tileDMA, 640u * 480u * 4u);

            // Unpack inner [PAD .. PAD+tileW, PAD .. PAD+tileH] from MEM1 DMA into MEM2 strip on the fly
            for (int r = 0; r < tileH; ++r) {
                const int srcR = r + PAD;
                const u32 rowBlockBase = ((u32)(srcR >> 2) * (640u >> 2)) << 6;
                const u32 subRowBase   = ((u32)(srcR & 3) << 2) << 1;
                u8* __restrict dst = s_rowStrip + ((size_t)r * (size_t)outW + (size_t)xStart) * 3u;

                int c = 0;
                // PAD == 4 is 4-pixel aligned; fast path 4 pixels per GX block with 32-bit MEM2 writes
                for (; c + 3 < tileW; c += 4) {
                    const u32 blk = rowBlockBase + (((u32)(c + PAD) >> 2) << 6) + subRowBase;
                    const u8* __restrict ar = s_tileDMA + blk;
                    const u8* __restrict gb = ar + 32;

                    const u32 r0 = ar[1], g0 = gb[0], b0 = gb[1];
                    const u32 r1 = ar[3], g1 = gb[2], b1 = gb[3];
                    const u32 r2 = ar[5], g2 = gb[4], b2 = gb[5];
                    const u32 r3 = ar[7], g3 = gb[6], b3 = gb[7];

                    u32* __restrict dst32 = (u32*)(dst + c * 3);
                    dst32[0] = (r0 << 24) | (g0 << 16) | (b0 << 8) | r1;
                    dst32[1] = (g1 << 24) | (b1 << 16) | (r2 << 8) | g2;
                    dst32[2] = (b2 << 24) | (r3 << 16) | (g3 << 8) | b3;
                }
                for (; c < tileW; ++c) {
                    const int srcC = c + PAD;
                    const u32 off = rowBlockBase + (((u32)srcC >> 2) << 6) + subRowBase + ((u32)(srcC & 3) << 1);
                    dst[c * 3 + 0] = s_tileDMA[off + 1];
                    dst[c * 3 + 1] = s_tileDMA[off + 32];
                    dst[c * 3 + 2] = s_tileDMA[off + 33];
                }
            }
        }

        // Sequential write of all tileH scanlines for this strip
        fwrite(s_rowStrip, 1, (size_t)tileH * (size_t)outW * 3u, fp);
    }

    fclose(fp);
    renderSystemSet3D(view);
    return true;
}
