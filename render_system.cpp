#include "render_system.h"
#include "gx_video.h"
#include "scene_models.h"
#include "tev_fluid.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <fat.h>
#include <malloc.h>
#include <sys/stat.h>
#include <ogc/usb.h>

static bool  s_fatMounted = false;
static u8*   s_tileR8     = nullptr; // 640x480x1 eTC GX_CTF_R8 in MEM1 (300 KB)
static u8*   s_tileGB8    = nullptr; // 640x480x2 eTC GX_CTF_GB8 in MEM1 (600 KB)
static u8*   s_rowStrip   = nullptr; // 15360x472x3 in MEM2 (~21.7 MB)
static char* s_ioBuf      = nullptr; // 2 MB stdio buffer in MEM2

void renderSystemInit() {
    s_fatMounted = fatInitDefault();
    s_tileR8  = (u8*)memalign(32, 640u * 480u * 1u);
    s_tileGB8 = (u8*)memalign(32, 640u * 480u * 2u);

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


int renderSystemScanStorages(StorageDevice* outDevs, int maxDevs) {
    if (!s_fatMounted) s_fatMounted = fatInitDefault();
    int count = 0;
    struct stat st;
    if (count < maxDevs && stat("sd:/", &st) == 0) {
        snprintf(outDevs[count].root, sizeof(outDevs[count].root), "sd:/");
        snprintf(outDevs[count].label, sizeof(outDevs[count].label), "SD CARD");
        count++;
    }
    if (count < maxDevs && stat("usb:/", &st) == 0) {
        usb_device_entry entries[8];
        u8 usbCount = 0;
        if (USB_GetDeviceList(entries, 8, 0x08, &usbCount) >= 0 && usbCount > 0) {
            for (u8 i = 0; i < usbCount && count < maxDevs; ++i) {
                snprintf(outDevs[count].root, sizeof(outDevs[count].root), "usb:/");
                snprintf(outDevs[count].label, sizeof(outDevs[count].label), "USB MSC %04X:%04X", entries[i].vid, entries[i].pid);
                count++;
            }
        } else {
            snprintf(outDevs[count].root, sizeof(outDevs[count].root), "usb:/");
            snprintf(outDevs[count].label, sizeof(outDevs[count].label), "USB MSC");
            count++;
        }
    }
    return count;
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

bool renderSystemExportTGA(Mtx view, int outW, int outH, int& shotIdx, const char* rootPrefix) {
    if (!s_fatMounted) s_fatMounted = fatInitDefault();
    if (!s_fatMounted || !s_tileR8 || !s_tileGB8 || !s_rowStrip) return false;

    const size_t fullImageBytes = (size_t)outW * (size_t)outH * 3u;
    const size_t availMem2 = ((uintptr_t)SYS_GetArena2Hi() > (uintptr_t)s_rowStrip + 4096u)
                           ? ((uintptr_t)SYS_GetArena2Hi() - (uintptr_t)s_rowStrip - 4096u) : 0u;
    const bool fullFrameInMem2 = (fullImageBytes <= availMem2);

    char path[64];
    int idx = shotIdx++;
    const char* prefix = (rootPrefix && rootPrefix[0]) ? rootPrefix : "sd:/";
    snprintf(path, sizeof(path), "%sphysx_%dx%d_%02d.tga", prefix, outW, outH, idx);
    FILE* fp = fopen(path, "wb");
    if (!fp) return false;
    if (s_ioBuf) setvbuf(fp, s_ioBuf, _IOFBF, 2u * 1024u * 1024u);

    u8 tgaHdr[18] = {};
    tgaHdr[2]  = 2;
    tgaHdr[12] = (u8)(outW & 0xFF);
    tgaHdr[13] = (u8)((outW >> 8) & 0xFF);
    tgaHdr[14] = (u8)(outH & 0xFF);
    tgaHdr[15] = (u8)((outH >> 8) & 0xFF);
    tgaHdr[16] = 24;
    tgaHdr[17] = 0x20;
    fwrite(tgaHdr, 1, sizeof(tgaHdr), fp);

    constexpr int PAD = 4;
    constexpr int STEP_W = 640 - PAD * 2; // 632 inner pixels per tile
    constexpr int STEP_H = 480 - PAD * 2; // 472 inner pixels per tile (625 tiles total)
    int tilesX = (outW + STEP_W - 1) / STEP_W;
    int tilesY = (outH + STEP_H - 1) / STEP_H;

    const float nearZ = 0.1f, farZ = 100.0f;
    const float fullTop = nearZ * tanf(45.0f * 0.5f * 3.14159265f / 180.0f);
    const float fullRight = fullTop * ((float)outW / (float)outH);

    for (int ty = 0; ty < tilesY; ++ty) {
        int yStart = ty * STEP_H;
        int tileH = (outH - yStart > STEP_H) ? STEP_H : (outH - yStart);

        for (int tx = 0; tx < tilesX; ++tx) {
            int xStart = tx * STEP_W;
            int tileW = (outW - xStart > STEP_W) ? STEP_W : (outW - xStart);

            // Update TV progress once every 5 rows (only 5 VSync stalls across entire 16K export)
            if (tx == 0 && (ty % 5) == 0) {
                renderSystemSet3D(view);
                char msg[80];
                snprintf(msg, sizeof(msg), "RENDERING %dX%d (%s) ROW %d/%d", outW, outH, fullFrameInMem2 ? "MEM2 FULL" : "MEM2 STRIP", ty + 1, tilesY);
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

            // Hardware eTC copy: pass 1 extracts R8 (8x4 tiles, keep EFB), pass 2 extracts GB8 (4x4 tiles, clear EFB)
            GX_SetTexCopySrc(0, 0, 640, 480);
            GX_SetTexCopyDst(640, 480, GX_CTF_R8, GX_FALSE);
            GX_CopyTex(s_tileR8, GX_FALSE);

            GX_SetTexCopySrc(0, 0, 640, 480);
            GX_SetTexCopyDst(640, 480, GX_CTF_GB8, GX_FALSE);
            GX_CopyTex(s_tileGB8, GX_TRUE);

            GX_PixModeSync();
            GX_DrawDone();
            DCInvalidateRange(s_tileR8,  640u * 480u * 1u);
            DCInvalidateRange(s_tileGB8, 640u * 480u * 2u);

            // Unpack eTC R8 (8x4 blocks) + GB8 (4x4 blocks) from MEM1 into linear RGB24 in MEM2
            const size_t dstBaseRow = fullFrameInMem2 ? (size_t)yStart : 0u;
            for (int r = 0; r < tileH; ++r) {
                const int srcR = r + PAD;
                const u32 r8RowBase  = ((u32)(srcR >> 2) * (640u >> 3)) << 5; // 8x4 tiles = 32B
                const u32 r8SubRow   = ((u32)(srcR & 3)) << 3;
                const u32 gbRowBase  = ((u32)(srcR >> 2) * (640u >> 2)) << 5; // 4x4 tiles = 32B
                const u32 gbSubRow   = ((u32)(srcR & 3)) << 3;
                u8* __restrict dst   = s_rowStrip + ((dstBaseRow + (size_t)r) * (size_t)outW + (size_t)xStart) * 3u;

                int c = 0;
                // PAD == 4 aligns to 4-px GB8 blocks and half of 8-px R8 blocks
                for (; c + 3 < tileW; c += 4) {
                    const u32 srcC = (u32)(c + PAD);
                    const u8* __restrict rPtr  = s_tileR8  + r8RowBase + ((srcC >> 3) << 5) + r8SubRow + (srcC & 7u);
                    const u8* __restrict gbPtr = s_tileGB8 + gbRowBase + ((srcC >> 2) << 5) + gbSubRow;

                    // GX_CTF_GB8 stores [B, G] in memory; TGA expects [B, G, R]
                    const u32 r0 = rPtr[0], b0 = gbPtr[0], g0 = gbPtr[1];
                    const u32 r1 = rPtr[1], b1 = gbPtr[2], g1 = gbPtr[3];
                    const u32 r2 = rPtr[2], b2 = gbPtr[4], g2 = gbPtr[5];
                    const u32 r3 = rPtr[3], b3 = gbPtr[6], g3 = gbPtr[7];

                    u32* __restrict dst32 = (u32*)(dst + c * 3);
                    dst32[0] = (b0 << 24) | (g0 << 16) | (r0 << 8) | b1;
                    dst32[1] = (g1 << 24) | (r1 << 16) | (b2 << 8) | g2;
                    dst32[2] = (r2 << 24) | (b3 << 16) | (g3 << 8) | r3;
                }
                for (; c < tileW; ++c) {
                    const u32 srcC = (u32)(c + PAD);
                    const u32 rOff  = r8RowBase + ((srcC >> 3) << 5) + r8SubRow + (srcC & 7u);
                    const u32 gbOff = gbRowBase + ((srcC >> 2) << 5) + gbSubRow + ((srcC & 3u) << 1);
                    dst[c * 3 + 0] = s_tileGB8[gbOff + 0]; // B
                    dst[c * 3 + 1] = s_tileGB8[gbOff + 1]; // G
                    dst[c * 3 + 2] = s_tileR8[rOff];       // R
                }
            }
        }

        // Sequential write of all tileH scanlines for this strip
        if (!fullFrameInMem2) {
            fwrite(s_rowStrip, 1, (size_t)tileH * (size_t)outW * 3u, fp);
        }
    }

    if (fullFrameInMem2) {
        renderSystemSet3D(view);
        tevFluidDrawHudText("SAVING FULL MEM2 FRAME...", 24.0f, 24.0f, 2.0f, 120, 220, 90);
        gxVideoSwapBuffers();
        fwrite(s_rowStrip, 1, fullImageBytes, fp);
    }

    // 26-byte TGA 2.0 footer so strict parsers (Qt/Gwenview QTgaHandler) recognize TGA vs CUR/ICO
    static const u8 tgaFooter[26] = {
        0,0,0,0, 0,0,0,0,
        'T','R','U','E','V','I','S','I','O','N','-','X','F','I','L','E','.',0
    };
    fwrite(tgaFooter, 1, sizeof(tgaFooter), fp);
    fclose(fp);
    renderSystemSet3D(view);
    return true;
}
