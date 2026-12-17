#include "gx_video.h"
#include <cstring>
#include <malloc.h>

static constexpr u32 DEFAULT_FIFO_SIZE = 256 * 1024;

static void* s_frameBuffer[2] = { nullptr, nullptr };
static GXRModeObj* s_rmode = nullptr;
static u32 s_fb = 0;

void gxVideoInit() {
    VIDEO_Init();
    s_rmode = VIDEO_GetPreferredMode(nullptr);
    if (VIDEO_HaveComponentCable()) s_rmode = &TVNtsc480Prog;
    s_rmode->viWidth = 720;
    s_rmode->viXOrigin = 0;

    s_frameBuffer[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(s_rmode));
    s_frameBuffer[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(s_rmode));

    VIDEO_Configure(s_rmode);
    VIDEO_SetNextFramebuffer(s_frameBuffer[s_fb]);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (s_rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();

    void* gpFifo = memalign(32, DEFAULT_FIFO_SIZE);
    memset(gpFifo, 0, DEFAULT_FIFO_SIZE);
    GX_Init(gpFifo, DEFAULT_FIFO_SIZE);

    GXColor bg = { 0, 0, 0, 255 };
    GX_SetCopyClear(bg, 0x00ffffff);
    GX_SetViewport(0, 0, s_rmode->fbWidth, s_rmode->efbHeight, 0, 1);

    f32 yscale = GX_GetYScaleFactor(s_rmode->efbHeight, s_rmode->xfbHeight);
    u32 xfbHeight = GX_SetDispCopyYScale(yscale);

    GX_SetScissor(0, 0, s_rmode->fbWidth, s_rmode->efbHeight);
    GX_SetDispCopySrc(0, 0, s_rmode->fbWidth, s_rmode->efbHeight);
    GX_SetDispCopyDst(s_rmode->fbWidth, xfbHeight);
    GX_SetCopyFilter(s_rmode->aa, s_rmode->sample_pattern, GX_TRUE, s_rmode->vfilter);
    GX_SetFieldMode(s_rmode->field_rendering,
        ((s_rmode->viHeight == 2 * s_rmode->xfbHeight) ? GX_ENABLE : GX_DISABLE));
    GX_SetCullMode(GX_CULL_NONE);
    GX_CopyDisp(s_frameBuffer[s_fb], GX_TRUE);
    GX_SetDispCopyGamma(GX_GM_1_0);
}

f32 gxVideoGetAspect() {
    return 16.0f / 9.0f;
}

void gxVideoSet3D(Mtx view) {
    GX_SetViewport(0, 0, s_rmode->fbWidth, s_rmode->efbHeight, 0, 1);
    GX_SetScissor(0, 0, s_rmode->fbWidth, s_rmode->efbHeight);

    Mtx44 proj;
    guPerspective(proj, 45.0f, gxVideoGetAspect(), 0.1f, 100.0f);
    GX_LoadProjectionMtx(proj, GX_PERSPECTIVE);

    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);

    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);

    GXLightObj lobj;
    guVector lpos = { 2.2f, 7.0f, 3.2f };
    guVecMultiply(view, &lpos, &lpos);

    GX_InitLightPos(&lobj, lpos.x, lpos.y, lpos.z);
    GX_InitSpecularDir(&lobj, -0.4f, -0.6f, -0.7f);
    GX_InitLightShininess(&lobj, 48.0f);
    GX_InitLightColor(&lobj, (GXColor){ 255, 245, 240, 255 });
    GX_InitLightSpot(&lobj, 0.0f, GX_SP_OFF);
    GX_InitLightDistAttn(&lobj, 20.0f, 1.0f, GX_DA_OFF);
    GX_LoadLightObj(&lobj, GX_LIGHT0);

    GX_SetNumChans(2);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanAmbColor(GX_COLOR0A0, (GXColor){ 26, 22, 20, 255 });
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 255, 255, 255 });

    GX_SetChanCtrl(GX_COLOR1A1, GX_ENABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_NONE, GX_AF_SPEC);
    GX_SetChanMatColor(GX_COLOR1A1, (GXColor){ 24, 18, 15, 255 });

    GX_SetNumTexGens(0);
    GX_SetNumTevStages(2);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR1A1);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_ONE, GX_CC_RASC, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
}

void gxVideoSetOrtho(f32 width, f32 height) {
    GX_SetViewport(0, 0, s_rmode->fbWidth, s_rmode->efbHeight, 0, 1);
    GX_SetScissor(0, 0, s_rmode->fbWidth, s_rmode->efbHeight);

    Mtx44 ortho;
    guOrtho(ortho, 0.0f, height, 0.0f, width, 0.0f, 1.0f);
    GX_LoadProjectionMtx(ortho, GX_ORTHOGRAPHIC);

    Mtx id;
    guMtxIdentity(id);
    GX_LoadPosMtxImm(id, GX_PNMTX0);

    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
}

void gxVideoSwapBuffers() {
    s_fb ^= 1;
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
    GX_CopyDisp(s_frameBuffer[s_fb], GX_TRUE);
    VIDEO_SetNextFramebuffer(s_frameBuffer[s_fb]);
    VIDEO_Flush();
    VIDEO_WaitVSync();
}
