#include "render_system.h"
#include "gx_video.h"
#include "scene_models.h"
#include "tev_fluid.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <fat.h>

static bool s_fatMounted = false;
static u8*  s_tileDMA    = nullptr; // 640x480x4 in MEM2 (32-byte aligned)
static u8*  s_rowStrip   = nullptr; // 15360x480x3 in MEM2 (~22 MB)

void renderSystemInit() {
    s_fatMounted = fatInitDefault();
    void* lo = SYS_GetArena2Lo();
    uintptr_t aligned = ((uintptr_t)lo + 31u) & ~31u;
    u32 dmaBytes   = 640u * 480u * 4u;
    u32 stripBytes = 15360u * 480u * 3u;
    if ((uintptr_t)SYS_GetArena2Hi() > aligned + dmaBytes + stripBytes + 1024u) {
        s_tileDMA  = (u8*)aligned;
        s_rowStrip = (u8*)(aligned + dmaBytes);
        SYS_SetArena2Lo((void*)(aligned + dmaBytes + stripBytes));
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

    fprintf(fp, "P6\n%d %d\n255\n", outW, outH);

    int tilesX = (outW + 639) / 640;
    int tilesY = (outH + 479) / 480;
    int totalTiles = tilesX * tilesY;

    const float nearZ = 0.1f, farZ = 100.0f;
    const float fullTop = nearZ * tanf(45.0f * 0.5f * 3.14159265f / 180.0f);
    const float fullRight = fullTop * gxVideoGetAspect();

    for (int ty = 0; ty < tilesY; ++ty) {
        int yStart = ty * 480;
        int tileH = (outH - yStart > 480) ? 480 : (outH - yStart);

        for (int tx = 0; tx < tilesX; ++tx) {
            int xStart = tx * 640;
            int tileW = (outW - xStart > 640) ? 640 : (outW - xStart);

            // Live progress bar on TV preview
            renderSystemSet3D(view);
            char msg[80];
            snprintf(msg, sizeof(msg), "RENDERING %dX%d TILE %d/%d", outW, outH, ty * tilesX + tx + 1, totalTiles);
            tevFluidDrawHudText(msg, 24.0f, 24.0f, 2.0f, 120, 220, 90);
            gxVideoSwapBuffers();

            // Capture sub-frustum tile into 640x480 EFB (HUD disabled for pure 3D capture)
            renderSystemSet3D(view);
            float u0 = (float)xStart / (float)outW;
            float u1 = (float)(xStart + tileW) / (float)outW;
            float v0 = (float)yStart / (float)outH;
            float v1 = (float)(yStart + tileH) / (float)outH;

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

            int copyW = (tileW + 3) & ~3;
            int copyH = (tileH + 3) & ~3;
            u8 flatFilter[7] = { 0, 0, 0, 64, 0, 0, 0 };
            GX_SetCopyFilter(GX_FALSE, nullptr, GX_TRUE, flatFilter);
            GX_SetTexCopySrc(0, 0, (u16)copyW, (u16)copyH);
            GX_SetTexCopyDst((u16)copyW, (u16)copyH, GX_TF_RGBA8, GX_FALSE);
            GX_CopyTex(s_tileDMA, GX_TRUE);
            GX_PixModeSync();
            GX_DrawDone();
            DCInvalidateRange(s_tileDMA, (u32)(copyW * copyH * 4));

            // Unpack tile into contiguous MEM2 scanline strip (zero SD seeks!)
            for (int r = 0; r < tileH; ++r) {
                u8* dst = s_rowStrip + ((size_t)r * (size_t)outW + (size_t)xStart) * 3u;
                for (int c = 0; c < tileW; ++c) {
                    u32 off = (((r >> 2) * (copyW >> 2) + (c >> 2)) << 6) + (((r & 3) << 2) + (c & 3)) * 2;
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
