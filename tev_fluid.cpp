#include "gx_video.h"
#include "tev_fluid.h"
#include "scene_models.h"
#include <cmath>
#include <cstdlib>
#include <cstring>

static u32 s_rng = 0x12345678u;
static inline u32 fastRand() {
    s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
    return s_rng;
}
static inline int fastRand100() { return (int)(((fastRand() >> 16) * 100u) >> 16); }
static inline float fastInvSqrt(float x) {
    if (1e-8f > x) return 0.0f;
    float est; asm volatile ("frsqrte %0, %1" : "=f"(est) : "f"(x));
    return est * (1.5f - 0.5f * x * est * est);
}

static constexpr int TEV_MAX_PARTICLES = 1024;
struct FluidParticle {
    float x, y, z;
    float vx, vy, vz;
    float radius;
    bool active;
};

static FluidParticle s_parts[TEV_MAX_PARTICLES];
static int s_spawnCursor = 0;
static float s_poolY = -0.695f;
static bool s_debugParticles = false;
static bool s_showHud = true;
bool tevFluidGetHud() { return s_showHud; }
void tevFluidSetHud(bool show) { s_showHud = show; }
void tevFluidToggleHud() { s_showHud = !s_showHud; }
void tevFluidToggleVisualizer() { s_debugParticles = !s_debugParticles; }
static int s_prevMinY = 1, s_prevMaxY = 46;
static constexpr int NX = 24, NY = 48, NZ = 24;
static constexpr float minX = -1.16f, maxX = 1.16f, dx = (maxX - minX) / (NX - 1);
static constexpr float minY = -0.72f, maxY = 1.48f, dy = (maxY - minY) / (NY - 1);
static constexpr float minZ = -1.16f, maxZ = 1.16f, dz = (maxZ - minZ) / (NZ - 1);
static float grid[NY][NZ][NX];
static float smoothG[NY][NZ][NX];
static float vxPos[NY][NZ][NX][3];
static float vxNorm[NY][NZ][NX][3];
static u8    vIdx[NY][NZ][NX];


// =============================================================================
// REAL-WII-SAFE TEV GPGPU PHYSICS PIPELINE (1024 Particles in 64x16 RGBA8 Tiles)
// =============================================================================
static constexpr int VEL_TILE_W = 64;
static constexpr int VEL_TILE_H = 16;
static constexpr float DRAG_VEL_SCALE = 32.0f;
static constexpr float GRAV_VEL_SCALE = 32.0f;
static constexpr float POS8_XZ_MIN    = -1.12f;
static constexpr float POS8_XZ_SCALE  = 112.0f;
static constexpr float POS8_Y_MIN     = -0.75f;
static constexpr float POS8_Y_SCALE   = 112.0f;
static constexpr int   POS8_BIAS      = 32;

static u8 s_velDampTex[VEL_TILE_W * VEL_TILE_H * 4] ATTRIBUTE_ALIGN(32);
static u8 s_gravTex[VEL_TILE_W * VEL_TILE_H * 4]    ATTRIBUTE_ALIGN(32);
static u8 s_posStepTex[VEL_TILE_W * VEL_TILE_H * 4] ATTRIBUTE_ALIGN(32);
static u8 s_posVelTex[VEL_TILE_W * VEL_TILE_H * 4]  ATTRIBUTE_ALIGN(32);
static u8 s_velDampOut[VEL_TILE_W * VEL_TILE_H * 4] ATTRIBUTE_ALIGN(32);
static u8 s_gravOut[VEL_TILE_W * VEL_TILE_H * 4]    ATTRIBUTE_ALIGN(32);
static u8 s_posStepOut[VEL_TILE_W * VEL_TILE_H * 4] ATTRIBUTE_ALIGN(32);
static u8 s_posClampOut[VEL_TILE_W * VEL_TILE_H * 4] ATTRIBUTE_ALIGN(32);
static u8 s_sphereOut[VEL_TILE_W * VEL_TILE_H * 4]   ATTRIBUTE_ALIGN(32);
static s8 s_velSign[TEV_MAX_PARTICLES][3];

static bool s_velDampReady = false;
static bool s_gravReady    = false;
static bool s_posStepReady = false;

static GXTexObj s_velDragTexObj, s_gravTexObj, s_posStepTexObj, s_posVelTexObj, s_posClampTexObj, s_sphereTexObj;

static inline u32 texelOffsetRGBA8(int x, int y, int width) {
    return (((y >> 2) * (width >> 2) + (x >> 2)) * 64) + (((y & 3) * 4) + (x & 3)) * 2;
}
static inline u8 packSpeed8(float v) {
    float av = fabsf(v);
    int q = ((int)(av * DRAG_VEL_SCALE)) & ~3;
    return (u8)(q > 252 ? 252 : q);
}
static inline u8 packSignedVy8(float vy) {
    int q = 128 + (((int)(vy * GRAV_VEL_SCALE)) & ~3);
    return (u8)(q < 4 ? 4 : (q > 252 ? 252 : q));
}
static inline u8 packPosCoord8(float v, float minV, float scale) {
    int q = ((int)((v - minV) * scale)) & ~3;
    return (u8)(q < 0 ? 0 : (q > 252 ? 252 : q));
}
static inline u8 packPosDelta8(float dUnits, float scale) {
    int q = POS8_BIAS + ((((int)(dUnits * scale + (dUnits >= 0.0f ? 2.0f : -2.0f))) / 4) * 4);
    return (u8)(q < 4 ? 4 : (q > 252 ? 252 : q));
}
static void drawGPGPUQuad() {
    // Uses the exact same GX_VTXFMT0 (POS_XYZ, NRM_XYZ, CLR_RGBA) as scene_models.cpp—ZERO CP/T&L format switching!
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(0.0f, 0.0f, 0.0f);                      GX_Normal3f32(0.0f, 0.0f, 1.0f);
        GX_Position3f32((f32)VEL_TILE_W, 0.0f, 0.0f);           GX_Normal3f32(0.0f, 0.0f, 1.0f);
        GX_Position3f32((f32)VEL_TILE_W, (f32)VEL_TILE_H, 0.0f); GX_Normal3f32(0.0f, 0.0f, 1.0f);
        GX_Position3f32(0.0f, (f32)VEL_TILE_H, 0.0f);           GX_Normal3f32(0.0f, 0.0f, 1.0f);
    GX_End();
}

static void setupGPGPU2DState() {
    GX_SetViewport(0, 0, VEL_TILE_W, VEL_TILE_H, 0, 1);
    GX_SetScissor(0, 0, VEL_TILE_W, VEL_TILE_H);
    Mtx44 ortho; guOrtho(ortho, 0.0f, (f32)VEL_TILE_H, 0.0f, (f32)VEL_TILE_W, -1.0f, 1.0f);
    GX_LoadProjectionMtx(ortho, GX_ORTHOGRAPHIC);
    Mtx id; guMtxIdentity(id); GX_LoadPosMtxImm(id, GX_PNMTX0);

    // Generate UV = (x / 64, y / 16) directly from GX_TG_POS so we don't even touch GX_VA_TEX0!
    Mtx uvMtx;
    guMtxScale(uvMtx, 1.0f / (f32)VEL_TILE_W, 1.0f / (f32)VEL_TILE_H, 1.0f);
    GX_LoadTexMtxImm(uvMtx, GX_TEXMTX0, GX_MTX2x4);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX0);

    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetZCompLoc(GX_TRUE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    GX_SetNumChans(0);
    static u8 kNeutralVFilter[7] = { 0, 0, 21, 22, 21, 0, 0 };
    GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, kNeutralVFilter);
}

static void gxReassertSceneFormat() {
    // Modeled on WiiAvatar: GX_CopyTex() mutates vtx desc, blend, cull, dither, alpha-compare & VTXFMT1
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetDither(GX_FALSE);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetZCompLoc(GX_TRUE);
    GXRModeObj* rmode = VIDEO_GetPreferredMode(NULL);
    if (rmode) {
        GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_TRUE, rmode->vfilter);
    }
}

static void restoreRealWii3DState() {
    // Erase 64x16 scratch region using the same GX_VTXFMT0 quad
    // Section 7.1 (p.54): Keep NumTexGens >= 1 while NumChans == 0!
    GX_SetNumTexGens(1);
    GX_SetNumTevStages(1);
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 0, 0, 0, 255 });
    GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    drawGPGPUQuad();

    gxReassertSceneFormat();
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetNumChans(1);
    GX_SetNumTexGens(0);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 255, 255, 255 });
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
}

static void queueEFBTileRGBA8(void* dstBuf) {
    GX_SetTexCopySrc(0, 0, VEL_TILE_W, VEL_TILE_H);
    GX_SetTexCopyDst(VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_FALSE);
    GX_CopyTex(dstBuf, GX_FALSE);
}

static void runAllTEVPhysicsPasses() {
    const float dt = 1.0f / 60.0f;
    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        u32 off = texelOffsetRGBA8(i % VEL_TILE_W, i / VEL_TILE_W, VEL_TILE_W);
        const FluidParticle& p = s_parts[i];
        if (!p.active) {
            s_velSign[i][0] = s_velSign[i][1] = s_velSign[i][2] = 0;
            s_velDampTex[off+0]=255; s_velDampTex[off+1]=0; s_velDampTex[off+32]=0; s_velDampTex[off+33]=0;
            s_gravTex[off+0]=255; s_gravTex[off+1]=128; s_gravTex[off+32]=0; s_gravTex[off+33]=0;
            s_posStepTex[off+0]=255; s_posStepTex[off+1]=128; s_posStepTex[off+32]=128; s_posStepTex[off+33]=128;
            s_posVelTex[off+0]=255; s_posVelTex[off+1]=POS8_BIAS; s_posVelTex[off+32]=POS8_BIAS; s_posVelTex[off+33]=POS8_BIAS;
            continue;
        }
        s_velSign[i][0] = (p.vx >= 0.0f) ? 1 : -1;
        s_velSign[i][1] = (p.vy >= 0.0f) ? 1 : -1;
        s_velSign[i][2] = (p.vz >= 0.0f) ? 1 : -1;
        s_velDampTex[off+1]=packSpeed8(p.vx); s_velDampTex[off+32]=packSpeed8(p.vy); s_velDampTex[off+33]=packSpeed8(p.vz); s_velDampTex[off+0]=255;
        s_gravTex[off+1]=packSignedVy8(p.vy); s_gravTex[off+32]=0; s_gravTex[off+33]=0; s_gravTex[off+0]=255;
        s_posStepTex[off+1]  = packPosCoord8(p.x, POS8_XZ_MIN, POS8_XZ_SCALE);
        s_posStepTex[off+32] = packPosCoord8(p.y, POS8_Y_MIN,  POS8_Y_SCALE);
        s_posStepTex[off+33] = packPosCoord8(p.z, POS8_XZ_MIN, POS8_XZ_SCALE);
        s_posStepTex[off+0]  = 255;

        s_posVelTex[off+1]   = packPosDelta8(p.vx * dt, POS8_XZ_SCALE);
        s_posVelTex[off+32]  = packPosDelta8(p.vy * dt, POS8_Y_SCALE);
        s_posVelTex[off+33]  = packPosDelta8(p.vz * dt, POS8_XZ_SCALE);
        s_posVelTex[off+0]   = 255;
    }

    DCFlushRange(s_velDampTex, sizeof(s_velDampTex));
    DCFlushRange(s_gravTex, sizeof(s_gravTex));
    DCFlushRange(s_posStepTex, sizeof(s_posStepTex));
    DCFlushRange(s_posVelTex, sizeof(s_posVelTex));

    GX_InvalidateTexAll();
    setupGPGPU2DState();
    GX_SetDither(GX_FALSE);
    static u8 s_neutralVFilter[7] = { 0, 0, 21, 22, 21, 0, 0 };
    static u8 s_neutralSample[12][2] = {
        {6,6},{6,6},{6,6},{6,6},{6,6},{6,6},
        {6,6},{6,6},{6,6},{6,6},{6,6},{6,6}
    };
    GX_SetCopyFilter(GX_FALSE, s_neutralSample, GX_FALSE, s_neutralVFilter);

    // Pass 1: Velocity Damping -> DMA to s_velDampOut
    GX_InitTexObj(&s_velDragTexObj, s_velDampTex, VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_velDragTexObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_velDragTexObj, GX_TEXMAP0);
    GX_SetNumTevStages(1);
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 250, 254, 250, 255 });
    GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    drawGPGPUQuad();
    queueEFBTileRGBA8(s_velDampOut);

    // Pass 2: Gravity + Terminal Velocity Clamp -> DMA to s_gravOut
    GX_InitTexObj(&s_gravTexObj, s_gravTex, VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_gravTexObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_gravTexObj, GX_TEXMAP0);
    GX_SetNumTevStages(2);
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 4, 0, 0, 255 });
    GX_SetTevKColor(GX_KCOLOR1, (GXColor){ 8, 0, 0, 255 });
    GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_KONST, GX_CC_ONE, GX_CC_TEXC);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K1);
    GX_SetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_KONST, GX_CC_CPREV, GX_CC_KONST, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    drawGPGPUQuad();
    queueEFBTileRGBA8(s_gravOut);

    // Pass 3: Position Integration -> DMA to s_posStepOut
    GX_InitTexObj(&s_posStepTexObj, s_posStepTex, VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_posStepTexObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_posStepTexObj, GX_TEXMAP0);
    GX_InitTexObj(&s_posVelTexObj, s_posVelTex, VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_posVelTexObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_posVelTexObj, GX_TEXMAP1);
    GX_SetNumTevStages(3);
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ (u8)POS8_BIAS, (u8)POS8_BIAS, (u8)POS8_BIAS, 255 });
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
    GX_SetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP1, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_TEXC, GX_CC_ONE, GX_CC_C0);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevKColorSel(GX_TEVSTAGE2, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE2, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_KONST, GX_CC_ONE, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE2, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    drawGPGPUQuad();
    queueEFBTileRGBA8(s_posStepOut);
    GX_PixModeSync();
    GX_InvalidateTexAll();

    // Pass 4 (Piece 1): Hardware TEV Basin Wall & Floor Clamping (R=X, G=Y, B=Z)
    GX_InitTexObj(&s_posClampTexObj, s_posStepOut, VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_posClampTexObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_posClampTexObj, GX_TEXMAP0);
    GX_SetNumTevStages(6);
    // K0 = min bounds: X=-1.03f (8), Y=-0.66f (8), Z=-1.03f (8)
    // K1 = max bounds: X=+1.03f (240), Y=+1.12f (208), Z=+1.03f (240)
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 8, 8, 8, 255 });
    GX_SetTevKColor(GX_KCOLOR1, (GXColor){ 240, 252, 252, 255 });
    GX_SetTevKColor(GX_KCOLOR2, (GXColor){ 64, 0, 32, 128 });

    // Stage 0: Color clamps X >= K0.r; Alpha sets 128 if K0.g > TEXC.g (floor hit)
    GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    GX_SetTevKAlphaSel(GX_TEVSTAGE0, GX_TEV_KASEL_K2_A);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_TEXC, GX_CC_KONST, GX_CC_TEXC, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_KONST, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
    GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Configure SWAP1 (G->R) and SWAP2 (B->R) so R8_GT compares Y and Z channels
    GX_SetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_GREEN, GX_CH_RED,   GX_CH_BLUE, GX_CH_GREEN);
    GX_SetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_BLUE,  GX_CH_GREEN, GX_CH_RED,  GX_CH_ALPHA);

    // Stage 1: CPREV.r = min(CPREV.r, K1.r); Alpha sets bit 7 (128) if unclamped Y <= K0.g (floor hit)
    GX_SetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K1);
    GX_SetTevKAlphaSel(GX_TEVSTAGE1, GX_TEV_KASEL_K0_G);
    GX_SetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP1);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_KONST, GX_CC_KONST, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_TEXA, GX_CA_KONST, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 2: CPREV.g = max(CPREV.g, K0.g) via SWAP1 + R8_GT; Alpha preserves floor bit
    GX_SetTevKColorSel(GX_TEVSTAGE2, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP1, GX_TEV_SWAP1);
    GX_SetTevOrder(GX_TEVSTAGE2, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE2, GX_CC_CPREV, GX_CC_KONST, GX_CC_CPREV, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE2, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 3: CPREV.g = min(CPREV.g, K1.g) via SWAP1 + R8_GT; Alpha preserves floor bit
    GX_SetTevKColorSel(GX_TEVSTAGE3, GX_TEV_KCSEL_K1);
    GX_SetTevSwapMode(GX_TEVSTAGE3, GX_TEV_SWAP1, GX_TEV_SWAP1);
    GX_SetTevOrder(GX_TEVSTAGE3, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE3, GX_CC_CPREV, GX_CC_KONST, GX_CC_KONST, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE3, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE3, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 4: CPREV.b = max(CPREV.b, K0.b) via SWAP2 + R8_GT; Alpha preserves floor bit
    GX_SetTevKColorSel(GX_TEVSTAGE4, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE4, GX_TEV_SWAP2, GX_TEV_SWAP2);
    GX_SetTevOrder(GX_TEVSTAGE4, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE4, GX_CC_CPREV, GX_CC_KONST, GX_CC_CPREV, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE4, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE4, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE4, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 5: CPREV.b = min(CPREV.b, K1.b) via SWAP2 + R8_GT; Alpha preserves floor bit
    GX_SetTevKColorSel(GX_TEVSTAGE5, GX_TEV_KCSEL_K1);
    GX_SetTevSwapMode(GX_TEVSTAGE5, GX_TEV_SWAP2, GX_TEV_SWAP2);
    GX_SetTevOrder(GX_TEVSTAGE5, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE5, GX_CC_CPREV, GX_CC_KONST, GX_CC_KONST, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE5, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevAlphaIn(GX_TEVSTAGE5, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevAlphaOp(GX_TEVSTAGE5, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    drawGPGPUQuad();
    queueEFBTileRGBA8(s_posClampOut);

    // Pass 5 (Piece 3A): 13-Stage TEV Euclidean Squared-Distance Sphere Deflector
    // Outputs hit flags in Red channel (s_sphereOut[off+1]): 0x80 = Sphere 1, 0x40 = Sphere 2
    // Sphere 1: (-0.17, 1.38, 0.0) -> POS8 (104, 236, 124)
    // Sphere 2: (+0.17, 1.38, 0.0) -> POS8 (144, 236, 124)
    // Radius^2 * 4 threshold in K2.r = 37 (R = 0.435f)
    GX_InitTexObj(&s_sphereTexObj, s_posStepOut, VEL_TILE_W, VEL_TILE_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_sphereTexObj, GX_NEAR, GX_NEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_sphereTexObj, GX_TEXMAP0);
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 104, 236, 124, 255 }); // Sphere 1 center
    GX_SetTevKColor(GX_KCOLOR1, (GXColor){ 144, 236, 124, 255 }); // Sphere 2 center
    GX_SetTevKColor(GX_KCOLOR2, (GXColor){ 37,  128, 64,  255 }); // R=thresh(37), G=hit1(128), B=hit2(64)

    // SWAP1: R <- G; SWAP2: R <- B
    GX_SetTevSwapModeTable(GX_TEV_SWAP1, GX_CH_GREEN, GX_CH_RED,   GX_CH_BLUE, GX_CH_ALPHA);
    GX_SetTevSwapModeTable(GX_TEV_SWAP2, GX_CH_BLUE,  GX_CH_GREEN, GX_CH_RED,  GX_CH_ALPHA);

    // --- Sphere 1 ---
    // Stage 0: C0 = max(TEXC - K0, 0)
    GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_KONST, GX_CC_ONE, GX_CC_TEXC);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);

    // Stage 1: C0 = |TEXC - K0| = C0 + max(K0 - TEXC, 0)
    GX_SetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K0);
    GX_SetTevSwapMode(GX_TEVSTAGE1, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_C0, GX_CC_TEXC, GX_CC_ONE, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);

    // Stage 2: C1 = 4 * (dx1^2, dy1^2, dz1^2)
    GX_SetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE2, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_C0, GX_CC_C0, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_4, GX_TRUE, GX_TEVREG1);

    // Stage 3: CPREV.r = C1.r + C1.g (via SWAP1 on C1)
    GX_SetTevSwapMode(GX_TEVSTAGE3, GX_TEV_SWAP1, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE3, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE3, GX_CC_ZERO, GX_CC_C1, GX_CC_ONE, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 4: CPREV.r = C1.r + C1.g + C1.b (= 4*d1^2)
    GX_SetTevSwapMode(GX_TEVSTAGE4, GX_TEV_SWAP2, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE4, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE4, GX_CC_CPREV, GX_CC_C1, GX_CC_ONE, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE4, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 5: C2.r = (K2.r > CPREV.r) ? K2.g (128) : 0  [Sphere 1 Hit Flag]
    GX_SetTevKColorSel(GX_TEVSTAGE5, GX_TEV_KCSEL_K2);
    GX_SetTevSwapMode(GX_TEVSTAGE5, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE5, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE5, GX_CC_KONST, GX_CC_CPREV, GX_CC_HALF, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE5, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG2);

    // --- Sphere 2 ---
    // Stage 6: C0 = |TEXC - K1| (two-part abs via Stage 6 + Stage 7)
    GX_SetTevKColorSel(GX_TEVSTAGE6, GX_TEV_KCSEL_K1);
    GX_SetTevSwapMode(GX_TEVSTAGE6, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE6, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE6, GX_CC_ZERO, GX_CC_KONST, GX_CC_ONE, GX_CC_TEXC);
    GX_SetTevColorOp(GX_TEVSTAGE6, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);

    GX_SetTevKColorSel(GX_TEVSTAGE7, GX_TEV_KCSEL_K1);
    GX_SetTevSwapMode(GX_TEVSTAGE7, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE7, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE7, GX_CC_C0, GX_CC_TEXC, GX_CC_ONE, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE7, GX_TEV_SUB, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);

    // Stage 8: C1 = 4 * (dx2^2, dy2^2, dz2^2)
    GX_SetTevSwapMode(GX_TEVSTAGE8, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE8, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE8, GX_CC_ZERO, GX_CC_C0, GX_CC_C0, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE8, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_4, GX_TRUE, GX_TEVREG1);

    // Stage 9: CPREV.r = C1.r + C1.g (via SWAP1 on C1)
    GX_SetTevSwapMode(GX_TEVSTAGE9, GX_TEV_SWAP1, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE9, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE9, GX_CC_ZERO, GX_CC_C1, GX_CC_ONE, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE9, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 10: CPREV.r = C1.r + C1.g + C1.b (= 4*d2^2)
    GX_SetTevSwapMode(GX_TEVSTAGE10, GX_TEV_SWAP2, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE10, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE10, GX_CC_CPREV, GX_CC_C1, GX_CC_ONE, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE10, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    // Stage 11: CPREV.r = (K2.r > CPREV.r) ? 64 (0x40) : 0  [Sphere 2 Hit Flag]
    GX_SetTevKColorSel(GX_TEVSTAGE11, GX_TEV_KCSEL_K2);
    GX_SetTevSwapMode(GX_TEVSTAGE11, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE11, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE11, GX_CC_KONST, GX_CC_CPREV, GX_CC_HALF, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE11, GX_TEV_COMP_R8_GT, GX_TB_ZERO, GX_CS_DIVIDE_2, GX_TRUE, GX_TEVPREV);

    // Stage 12: CPREV = CPREV + C2 (combines Sphere 1 0x80 and Sphere 2 0x40 flags into Red)
    GX_SetNumTevStages(13);
    GX_SetTevSwapMode(GX_TEVSTAGE12, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE12, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE12, GX_CC_CPREV, GX_CC_C2, GX_CC_ONE, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE12, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    drawGPGPUQuad();
    queueEFBTileRGBA8(s_sphereOut);

    // Pipeline EFB copies without stalling the CPU FIFO mid-frame (second pass / VSync drains FIFO before frame N+1 readback)
    GX_PixModeSync();

    restoreRealWii3DState();
    s_velDampReady = s_gravReady = s_posStepReady = true;
}
static void applyAllTEVPhysicsReadback() {
    if (!s_posStepReady) return;
    DCInvalidateRange(s_velDampOut, sizeof(s_velDampOut));
    DCInvalidateRange(s_gravOut, sizeof(s_gravOut));
    DCInvalidateRange(s_posStepOut, sizeof(s_posStepOut));
    DCInvalidateRange(s_posClampOut, sizeof(s_posClampOut));
    DCInvalidateRange(s_sphereOut, sizeof(s_sphereOut));
    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        FluidParticle& a = s_parts[i];
        if (!a.active || s_velSign[i][0] == 0) continue;
        u32 off = texelOffsetRGBA8(i % VEL_TILE_W, i / VEL_TILE_W, VEL_TILE_W);

        float tevVx = (float)s_velSign[i][0] * ((float)(s_velDampOut[off+1]  & ~3) / DRAG_VEL_SCALE);
        float tevVz = (float)s_velSign[i][2] * ((float)(s_velDampOut[off+33] & ~3) / DRAG_VEL_SCALE);
        a.vx = (fabsf(tevVx) > 0.01f) ? (0.75f * a.vx + 0.25f * tevVx) : (a.vx * 0.96f);
        a.vz = (fabsf(tevVz) > 0.01f) ? (0.75f * a.vz + 0.25f * tevVz) : (a.vz * 0.96f);

        float tevVy = (float)((int)(s_gravOut[off+1] & ~3) - 128) / GRAV_VEL_SCALE;
        a.vy = 0.70f * a.vy + 0.30f * tevVy;

        u8 hitMask = s_posClampOut[off + 0];
        float tevX = POS8_XZ_MIN + ((float)(s_posClampOut[off+1]  & ~3) / POS8_XZ_SCALE);
        float tevY = POS8_Y_MIN  + ((float)(s_posClampOut[off+32] & ~3) / POS8_Y_SCALE);
        float tevZ = POS8_XZ_MIN + ((float)(s_posClampOut[off+33] & ~3) / POS8_XZ_SCALE);
        if ((hitMask & 0x80) && a.y <= -0.60f && a.vy < 0.0f) {
            a.vy *= 0.65f;
        }
        if (fabsf(a.x) > 0.98f) a.x = 0.85f * a.x + 0.15f * tevX;
        if (fabsf(a.z) > 0.98f) a.z = 0.85f * a.z + 0.15f * tevZ;
        if (a.y <= -0.15f && tevY < a.y) a.y = 0.92f * a.y + 0.08f * tevY;
        if (a.y > 0.0f) { a.vx *= 0.85f; a.vz *= 0.85f; }

        u8 sphMask = s_sphereOut[off + 1];
        if (sphMask & 0xC0) {
            const float scx = (sphMask & 0x80) ? -0.17f : 0.17f;
            const float scy = 1.38f, scz = 0.0f, sRad = 0.40f + a.radius;
            float dx = a.x - scx, dy = a.y - scy, dz = a.z - scz;
            float d2 = dx*dx + dy*dy + dz*dz;
            if (d2 < sRad * sRad && d2 > 1e-6f) {
                float invD = fastInvSqrt(d2);
                float d = d2 * invD;
                float nx = dx * invD, ny = dy * invD, nz = dz * invD;
                float pen = sRad - d;
                a.x += nx * pen; a.y += ny * pen; a.z += nz * pen;
                float vn = a.vx * nx + a.vy * ny + a.vz * nz;
                if (vn < 0.0f) {
                    a.vx -= 1.25f * vn * nx;
                    a.vy -= 1.25f * vn * ny;
                    a.vz -= 1.25f * vn * nz;
                }
            }
        }
    }
}

void tevFluidReset() {
    s_velDampReady = s_gravReady = s_posStepReady = false;
    memset(s_parts, 0, sizeof(s_parts));
    s_spawnCursor = 0; s_poolY = -0.695f; s_prevMinY = 1; s_prevMaxY = 26;
    memset(grid, 0, sizeof(grid)); memset(smoothG, 0, sizeof(smoothG)); memset(vIdx, 0, sizeof(vIdx));
}

float tevFluidGetPoolHeight() { return s_poolY; }

void tevFluidStep(int frame) {
    const float dt = 1.0f / 60.0f;
    applyAllTEVPhysicsReadback();

    if (945 > frame) {
        for (int i = 0; i != 3; ++i) {
            FluidParticle& p = s_parts[s_spawnCursor];
            s_spawnCursor = (s_spawnCursor + 1) % TEV_MAX_PARTICLES;
            p.x = 0.0f + ((fastRand100()) - 50) * 0.0001f;
            p.y = 1.12f;
            p.z = 0.0f + ((fastRand100()) - 50) * 0.0001f;
            p.vx = ((fastRand100()) - 50) * 0.005f;
            p.vy = -2.2f;
            p.vz = ((fastRand100()) - 50) * 0.005f;
            p.radius = 0.028f + ((int)(fastRand() & 7u)) * 0.0008f;
            p.active = true;
        }
    }

    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        FluidParticle& a = s_parts[i];
        if (!a.active) continue;
        a.vy -= 16.0f * dt;
        if (a.vy < -3.8f) a.vy = -3.8f;
        a.x  += a.vx * dt;
        a.y  += a.vy * dt;
        a.z  += a.vz * dt;
    }

    constexpr int H_N = 16;
    static int head[H_N][H_N][H_N], nextP[TEV_MAX_PARTICLES];
    static u8 cX[TEV_MAX_PARTICLES], cY[TEV_MAX_PARTICLES], cZ[TEV_MAX_PARTICLES];
    memset(head, -1, sizeof(head));

    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        FluidParticle& a = s_parts[i]; if (!a.active) continue;
        int hx = (int)((a.x + 1.2f) * 6.6f); hx = 0 > hx ? 0 : (hx >= H_N ? H_N - 1 : hx);
        int hy = (int)((a.y + 0.8f) * 7.2f); hy = 0 > hy ? 0 : (hy >= H_N ? H_N - 1 : hy);
        int hz = (int)((a.z + 1.2f) * 6.6f); hz = 0 > hz ? 0 : (hz >= H_N ? H_N - 1 : hz);
        cX[i] = (u8)hx; cY[i] = (u8)hy; cZ[i] = (u8)hz;
        nextP[i] = head[hy][hz][hx]; head[hy][hz][hx] = i;
    }

    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        FluidParticle& a = s_parts[i]; if (!a.active) continue;
        int hx = cX[i], hy = cY[i], hz = cZ[i], nChecks = 0;

        for (int dz = -1; dz <= 1 && 8 > nChecks; ++dz) if (hz+dz >= 0 && H_N > hz+dz)
        for (int dy = -1; dy <= 1; ++dy) if (hy+dy >= 0 && H_N > hy+dy)
        for (int dx = -1; dx <= 1; ++dx) if (hx+dx >= 0 && H_N > hx+dx)
        for (int j = head[hy+dy][hz+dz][hx+dx]; j != -1; j = nextP[j]) {
            if (j <= i) continue;
            FluidParticle& b = s_parts[j]; if (!b.active) continue;
            if (++nChecks > 8) break;
            float dxp = b.x - a.x, dyp = b.y - a.y, dzp = b.z - a.z, rSum = a.radius + b.radius;
            float d2 = dxp*dxp + dyp*dyp + dzp*dzp;
            if (rSum * rSum > d2 && d2 > 0.000001f) {
                if (false && 0.055f > a.radius) {
                    float m1 = a.radius*a.radius*a.radius, m2 = b.radius*b.radius*b.radius, invMt = 1.0f / (m1 + m2);
                    a.x = (a.x*m1 + b.x*m2)*invMt; a.y = (a.y*m1 + b.y*m2)*invMt; a.z = (a.z*m1 + b.z*m2)*invMt;
                    a.vx = (a.vx*m1 + b.vx*m2)*invMt; a.vy = (a.vy*m1 + b.vy*m2)*invMt; a.vz = (a.vz*m1 + b.vz*m2)*invMt;
                    a.radius = fminf(0.072f, fmaxf(a.radius, b.radius) + fminf(a.radius, b.radius) * 0.28f);
                    b.active = false;
                } else {
                    float invD = fastInvSqrt(d2); float d = d2 * invD; float pen = (rSum - d) * 0.52f;
                    float nx = dxp * invD, ny = dyp * invD, nz = dzp * invD;
                    a.x -= nx * pen; float yScale = 1.0f; a.y -= ny * pen * yScale; a.z -= nz * pen;
                    b.x += nx * pen; b.y += ny * pen * yScale; b.z += nz * pen;
                    float impScale = (frame >= 945) ? 0.12f : 0.45f;
                    a.vx -= nx * impScale; a.vz -= nz * impScale; b.vx += nx * impScale; b.vz += nz * impScale;
                    a.vy *= 0.50f; b.vy *= 0.50f;
                }
            }
        }

        if (-0.28f > a.y && 0.074f > a.radius) a.radius += 0.0018f;
        if (frame >= 945 && a.y < -0.15f) {
            a.vx *= 0.86f;
            a.vz *= 0.86f;
            a.vy *= 0.78f;
            if (fabsf(a.vx) < 0.015f) a.vx = 0.0f;
            if (fabsf(a.vz) < 0.015f) a.vz = 0.0f;
            if (fabsf(a.vy) < 0.025f) a.vy = 0.0f;
        }
        if (-0.695f + a.radius >= a.y) {
            a.y = -0.695f + a.radius;
            if (-1.8f > a.vy) {
                a.vy = fabsf(a.vy) * (0.35f + (fastRand100()) * 0.003f);
                a.vx += ((fastRand100()) - 50) * 0.032f; a.vz += ((fastRand100()) - 50) * 0.032f;
            } else {
                a.vy = 0.0f; a.vx = a.vx * 0.88f + (a.x * 0.012f); a.vz = a.vz * 0.88f + (a.z * 0.012f);
            }
        }

        if (a.x < -1.03f) { a.x = -1.03f; a.vx *= -0.4f; }
        if (a.x >  1.03f) { a.x =  1.03f; a.vx *= -0.4f; }
        if (a.z < -1.03f) { a.z = -1.03f; a.vz *= -0.4f; }
        if (a.z >  1.03f) { a.z =  1.03f; a.vz *= -0.4f; }
    }
}

static int s_gridYStart = 1, s_gridYEnd2 = 45;
void tevFluidUpdateTEV() {
    runAllTEVPhysicsPasses();
    int clearRows = s_prevMaxY - s_prevMinY + 1;
    if (clearRows > 0) {
        memset(&grid[s_prevMinY][0][0], 0, (size_t)clearRows * NZ * NX * sizeof(float));
        memset(&vIdx[s_prevMinY][0][0], 0, (size_t)clearRows * NZ * NX * sizeof(u8));
    }

    int minIy = NY - 2, maxIy = 1;
    float sumSettledY = 0.0f;
    int settledCnt = 0;
    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        if (s_parts[i].active && s_parts[i].y < 0.02f && fabsf(s_parts[i].vy) < 0.6f) {
            sumSettledY += s_parts[i].y;
            settledCnt++;
        }
    }
    if (settledCnt > 16) {
        float targetPoolY = (sumSettledY / (float)settledCnt) + 0.075f;
        if (targetPoolY < -0.68f) targetPoolY = -0.68f;
        if (targetPoolY > -0.06f) targetPoolY = -0.06f;
        s_poolY = 0.90f * s_poolY + 0.10f * targetPoolY;
    }
    for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
        const FluidParticle& p = s_parts[i];
        if (!p.active || p.y < s_poolY - 0.08f) continue;

        float rad = (p.y > -0.15f) ? 0.138f : fmaxf(0.155f, p.radius * 2.3f);
        float r2 = rad * rad;
        float invR2 = 1.0f / r2;
        int ix0 = (int)((p.x - rad - minX) / dx), ix1 = (int)((p.x + rad - minX) / dx);
        int iy0 = (int)((p.y - rad - minY) / dy), iy1 = (int)((p.y + rad - minY) / dy);
        int iz0 = (int)((p.z - rad - minZ) / dz), iz1 = (int)((p.z + rad - minZ) / dz);
        ix0 = 1 > ix0 ? 1 : ix0; ix1 = ix1 >= NX - 1 ? NX - 2 : ix1;
        iy0 = 1 > iy0 ? 1 : iy0; iy1 = iy1 >= NY - 1 ? NY - 2 : iy1;
        if (minIy > iy0) minIy = iy0;
        if (iy1 > maxIy) maxIy = iy1;
        iz0 = 1 > iz0 ? 1 : iz0; iz1 = iz1 >= NZ - 1 ? NZ - 2 : iz1;

        for (int iy = iy0; iy <= iy1; ++iy) {
            float wy = (minY + iy * dy) - p.y;
            float wy2 = wy * wy;
            for (int iz = iz0; iz <= iz1; ++iz) {
                float wz = (minZ + iz * dz) - p.z;
                float wyz2 = wy2 + wz * wz;
                for (int ix = ix0; ix <= ix1; ++ix) {
                    float wx = (minX + ix * dx) - p.x;
                    float d2 = wyz2 + wx * wx;
                    if (r2 > d2) {
                        float q = 1.0f - d2 * invR2;
                        grid[iy][iz][ix] += q * q;
                    }
                }
            }
        }
    }

    int yStart = 1 > minIy ? 1 : minIy;
    int yEnd = (NY - 1) > (maxIy + 1) ? (maxIy + 1) : (NY - 1);
    s_prevMinY = yStart > 1 ? yStart - 1 : 0;
    s_prevMaxY = ((NY - 1) > yEnd ? yEnd + 1 : NY) - 1;

    // Hardware TEV bilinear 3D grid smoothing pass (144x128 6x5 slice atlas) — replaces CPU smoothG loop!
    static constexpr int SM_COLS = 10, SM_W = 240, SM_H = 120;
    static u8 s_gridAtlas[SM_W * SM_H * 4] ATTRIBUTE_ALIGN(32);
    static GXTexObj s_gridAtlasObj;
    memset(s_gridAtlas, 0, sizeof(s_gridAtlas));
    for (int iy = s_prevMinY; iy <= s_prevMaxY && 50 > iy; ++iy) {
        int ox = (iy % SM_COLS) * NX, oz = (iy / SM_COLS) * NZ;
        for (int iz = 0; NZ > iz; ++iz) {
            for (int ix = 0; NX > ix; ++ix) {
                int v = (int)(grid[iy][iz][ix] * 128.0f);
                u8 b = (u8)(v > 255 ? 255 : (0 > v ? 0 : v));
                u32 off = texelOffsetRGBA8(ox + ix, oz + iz, SM_W);
                s_gridAtlas[off + 0] = 255; s_gridAtlas[off + 1] = b; s_gridAtlas[off + 32] = b; s_gridAtlas[off + 33] = b;
            }
        }
    }
    DCFlushRange(s_gridAtlas, sizeof(s_gridAtlas));
    GX_InvalidateTexAll();
    GX_SetViewport(0, 0, SM_W, SM_H, 0, 1);
    GX_SetScissor(0, 0, SM_W, SM_H);
    Mtx44 ortho; guOrtho(ortho, 0.0f, (f32)SM_H, 0.0f, (f32)SM_W, -1.0f, 1.0f);
    GX_LoadProjectionMtx(ortho, GX_ORTHOGRAPHIC);
    Mtx id; guMtxIdentity(id); GX_LoadPosMtxImm(id, GX_PNMTX0);
    Mtx uvMtx; guMtxScale(uvMtx, 1.0f / (f32)SM_W, 1.0f / (f32)SM_H, 1.0f);
    GX_LoadTexMtxImm(uvMtx, GX_TEXMTX0, GX_MTX2x4);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_POS, GX_TEXMTX0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    GX_SetNumChans(0);
    GX_InitTexObj(&s_gridAtlasObj, s_gridAtlas, SM_W, SM_H, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&s_gridAtlasObj, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&s_gridAtlasObj, GX_TEXMAP0);
    GX_SetNumTevStages(1);
    GX_SetTevSwapMode(GX_TEVSTAGE0, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(0.0f, 0.0f, 0.0f);            GX_Normal3f32(0, 0, 1);
        GX_Position3f32((f32)SM_W, 0.0f, 0.0f);       GX_Normal3f32(0, 0, 1);
        GX_Position3f32((f32)SM_W, (f32)SM_H, 0.0f);  GX_Normal3f32(0, 0, 1);
        GX_Position3f32(0.0f, (f32)SM_H, 0.0f);       GX_Normal3f32(0, 0, 1);
    GX_End();
    GX_SetTexCopySrc(0, 0, SM_W, SM_H);
    GX_SetTexCopyDst(SM_W, SM_H, GX_TF_RGBA8, GX_FALSE);
    GX_CopyTex(s_gridAtlas, GX_FALSE);
    GX_PixModeSync();
    if (!s_debugParticles) {
        gxReassertSceneFormat();
        GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        GX_SetNumChans(0);
        GX_SetNumTexGens(1);
        GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 0, 0, 0, 255 });
        GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
        GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_KONST);
        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
            GX_Position3f32(0.0f, 0.0f, 0.0f);            GX_Normal3f32(0, 0, 1);
            GX_Position3f32((f32)SM_W, 0.0f, 0.0f);       GX_Normal3f32(0, 0, 1);
            GX_Position3f32((f32)SM_W, (f32)SM_H, 0.0f);  GX_Normal3f32(0, 0, 1);
            GX_Position3f32(0.0f, (f32)SM_H, 0.0f);       GX_Normal3f32(0, 0, 1);
        GX_End();
    }
    GX_DrawDone();
    DCInvalidateRange(s_gridAtlas, sizeof(s_gridAtlas));
    for (int iy = yStart; yEnd > iy && 50 > iy; ++iy) {
        int ox = (iy % SM_COLS) * NX, oz = (iy / SM_COLS) * NZ;
        for (int iz = 1; NZ - 1 > iz; ++iz) {
            for (int ix = 1; NX - 1 > ix; ++ix) {
                u32 off = texelOffsetRGBA8(ox + ix, oz + iz, SM_W);
                grid[iy][iz][ix] = (float)s_gridAtlas[off + 1] * (1.0f / 128.0f);
            }
        }
    }
    gxReassertSceneFormat();
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetNumChans(1); GX_SetNumTexGens(0);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 255, 255, 255 });
    GX_SetNumTevStages(1); GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0); GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

    for (int iy = 1; iy <= 5 && iy < NY - 1; ++iy) {
        for (int iz = 1; iz < NZ - 1; ++iz) {
            grid[iy][iz][0]      = grid[iy][iz][1];
            grid[iy][iz][NX - 1] = grid[iy][iz][NX - 2];
        }
        for (int ix = 0; ix < NX; ++ix) {
            grid[iy][0][ix]      = grid[iy][1][ix];
            grid[iy][NZ - 1][ix] = grid[iy][NZ - 2][ix];
        }
    }
    s_gridYStart = yStart;
    s_gridYEnd2  = (NY - 2) > maxIy ? maxIy : (NY - 2);
}

void tevFluidDrawHudText(const char* str, float x0, float y0, float sc, u8 r, u8 g, u8 b) {
    if (!s_showHud) return;
    static const char* GLYPHS[38] = {
        "010101111101101","110101110101110","011100100100011","110101101101110","111100110100111",
        "111100110100100","011100101101011","101101111101101","111101111101111","111101111001111",
        "101101110101101","100100100100111","101111111101101","101111111101101","010101101101010",
        "110101110100100","010101101111011","110101110101101","011100010001110","111010010010010",
        "101101101101111","101101101101010","101101111111101","101101010101101","101101010010010",
        "111001010100111","111101101101111","010110010010111","110001010100111","110001010001110",
        "101101111001001","111100110001110","011100110101010","111001010100100","010101010101010",
        "010101011001110","010000000000010","001010010010100"
    };
    int quads = 0;
    for (const char* p = str; *p; ++p) if (*p != ' ') quads += 15;
    if (0 >= quads) return;

    GX_SetViewport(0, 0, 640, 480, 0, 1);
    GX_SetScissor(0, 0, 640, 480);
    Mtx44 ortho; guOrtho(ortho, 0.0f, 480.0f, 0.0f, 640.0f, -1.0f, 1.0f);
    GX_LoadProjectionMtx(ortho, GX_ORTHOGRAPHIC);
    Mtx id; guMtxIdentity(id); GX_LoadPosMtxImm(id, GX_PNMTX0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ r, g, b, 255 });
    GX_SetNumTexGens(0);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

    int len = 0;
    for (const char* p = str; *p; ++p) len++;
    float bgW = len * 4.0f * sc + 8.0f, bgH = 5.0f * sc + 6.0f;
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 10, 10, 10, 255 });
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(x0 - 4.0f,       y0 - 3.0f,       0.0f); GX_Normal3f32(0,0,1);
        GX_Position3f32(x0 - 4.0f + bgW, y0 - 3.0f,       0.0f); GX_Normal3f32(0,0,1);
        GX_Position3f32(x0 - 4.0f + bgW, y0 - 3.0f + bgH, 0.0f); GX_Normal3f32(0,0,1);
        GX_Position3f32(x0 - 4.0f,       y0 - 3.0f + bgH, 0.0f); GX_Normal3f32(0,0,1);
    GX_End();
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ r, g, b, 255 });
    float cx = x0;
    for (const char* p = str; *p; ++p) {
        char c = *p;
        int idx = -1;
        if (c >= 'A' && 'Z' >= c) idx = c - 'A';
        else if (c >= '0' && '9' >= c) idx = 26 + (c - '0');
        else if (c == ':') idx = 36;
        else if (c == '/') idx = 37;
        if (idx >= 0) {
            const char* gmap = GLYPHS[idx];
            for (int ry = 0; 5 > ry; ++ry) {
                for (int rx = 0; 3 > rx; ++rx) {
                    if (gmap[ry * 3 + rx] == '1') {
                        float px = cx + rx * sc, py = y0 + ry * sc;
                        GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
                            GX_Position3f32(px,      py,      0.0f); GX_Normal3f32(0,0,1);
                            GX_Position3f32(px + sc, py,      0.0f); GX_Normal3f32(0,0,1);
                            GX_Position3f32(px + sc, py + sc, 0.0f); GX_Normal3f32(0,0,1);
                            GX_Position3f32(px,      py + sc, 0.0f); GX_Normal3f32(0,0,1);
                        GX_End();
                    }
                }
            }
        }
        cx += 4.0f * sc;
    }
    gxReassertSceneFormat();
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 255, 255, 255 });
}

void tevFluidDraw(Mtx view) {
    GX_LoadPosMtxImm(view, GX_PNMTX0);
    if (s_debugParticles) {
        int activeCount = 0;
        for (int i = 0; i != TEV_MAX_PARTICLES; ++i) if (s_parts[i].active) activeCount++;
        if (activeCount > 0) {
            GX_ClearVtxDesc();
            GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
            GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
            GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
            GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
            GX_SetLineWidth(18, GX_TO_ZERO);
            GX_SetNumChans(1);
            GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
            GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 175, 45, 255 });
            GX_SetNumTexGens(0);
            GX_SetNumTevStages(1);
            GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
            GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
            GX_Begin(GX_LINES, GX_VTXFMT0, (u16)(activeCount * 2));
            for (int i = 0; i != TEV_MAX_PARTICLES; ++i) {
                if (!s_parts[i].active) continue;
                const FluidParticle& p = s_parts[i];
                GX_Position3f32(p.x, p.y - 0.012f, p.z);
                GX_Normal3f32(0.0f, 1.0f, 0.0f);
                GX_Color4u8(255, 190, 60, 255);
                GX_Position3f32(p.x + p.vx * 0.025f, p.y + 0.012f + p.vy * 0.025f, p.z + p.vz * 0.025f);
                GX_Normal3f32(0.0f, 1.0f, 0.0f);
                GX_Color4u8(255, 110, 20, 255);
            }
            GX_End();
        }
        tevFluidDrawHudText("TEV 3D DENSITY ATLAS 48 SLICES", 24.0f, 126.0f, 2.0f, 130, 220, 90);
        tevFluidDrawHudText("ORANGE: 1024 PARTICLES  B: MESH  1: TGA  2: HUD", 24.0f, 438.0f, 2.0f, 240, 200, 140);
        return;
    }
    // Draw solid under-surface liquid fill directly beneath the Surface Nets top skin
    if (s_poolY > -0.68f) {
        sceneDrawPoolSurface(view, s_poolY - 0.025f);
    }

    int yStart = s_gridYStart;
    int yEnd2  = s_gridYEnd2;
    int subStart = (int)((s_poolY - minY) / dy) - 1;
    if (subStart > yStart) yStart = subStart;
    constexpr float ISO = 0.20f;
    constexpr int CE[12][2] = {{0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}};

    for (int iy = yStart; iy < yEnd2; ++iy) {
        float y0 = minY + iy * dy;
        for (int iz = 1; iz != NZ - 2; ++iz) {
            float z0 = minZ + iz * dz;
            for (int ix = 1; ix != NX - 2; ++ix) {
                float c[8] = {
                    grid[iy][iz][ix],     grid[iy][iz][ix+1],
                    grid[iy][iz+1][ix],   grid[iy][iz+1][ix+1],
                    grid[iy+1][iz][ix],   grid[iy+1][iz][ix+1],
                    grid[iy+1][iz+1][ix], grid[iy+1][iz+1][ix+1]
                };
                int mask = 0;
                for (int k = 0; k != 8; ++k) if (c[k] >= ISO) mask |= (1 << k);
                if (mask == 0 || mask == 255) continue;

                float sx = 0.0f, sy = 0.0f, sz = 0.0f;
                int hits = 0;
                for (int e = 0; e != 12; ++e) {
                    int a = CE[e][0], b = CE[e][1];
                    if (((mask >> a) & 1) != ((mask >> b) & 1)) {
                        float diff = c[b] - c[a]; float t = fabsf(diff) > 1e-6f ? (ISO - c[a]) / diff : 0.5f;
                        float ax = (a & 1) ? 1.0f : 0.0f, bx = (b & 1) ? 1.0f : 0.0f;
                        float az = (a & 2) ? 1.0f : 0.0f, bz = (b & 2) ? 1.0f : 0.0f;
                        float ay = (a & 4) ? 1.0f : 0.0f, by = (b & 4) ? 1.0f : 0.0f;
                        sx += ax + t * (bx - ax);
                        sy += ay + t * (by - ay);
                        sz += az + t * (bz - az);
                        hits++;
                    }
                }
                float invH = 1.0f / (float)hits;
                vxPos[iy][iz][ix][0] = fmaxf(-1.04f, fminf(1.04f, minX + (ix + sx * invH) * dx));
                vxPos[iy][iz][ix][1] = y0 + (sy * invH) * dy;
                vxPos[iy][iz][ix][2] = fmaxf(-1.04f, fminf(1.04f, z0 + (sz * invH) * dz));
                float nx = grid[iy][iz][ix - 1] - grid[iy][iz][ix + 1];
                float ny = grid[iy - 1][iz][ix] - grid[iy + 1][iz][ix];
                float nz = grid[iy][iz - 1][ix] - grid[iy][iz + 1][ix];
                float invL = fastInvSqrt(nx*nx + ny*ny + nz*nz);
                if (invL > 0.0f) { vxNorm[iy][iz][ix][0] = nx*invL; vxNorm[iy][iz][ix][1] = ny*invL; vxNorm[iy][iz][ix][2] = nz*invL; }
                else { vxNorm[iy][iz][ix][0] = 0.0f; vxNorm[iy][iz][ix][1] = 1.0f; vxNorm[iy][iz][ix][2] = 0.0f; }
                vIdx[iy][iz][ix] = 1;
            }
        }
    }

    auto emitSN = [&](int ix, int iy, int iz) {
        GX_Position3f32(vxPos[iy][iz][ix][0], vxPos[iy][iz][ix][1], vxPos[iy][iz][ix][2]);
        GX_Normal3f32(vxNorm[iy][iz][ix][0], vxNorm[iy][iz][ix][1], vxNorm[iy][iz][ix][2]);
    };

    static u32 s_quadList[32768];
    int quadCount = 0;
    int yStart2 = 2 > yStart ? 2 : yStart;
    for (int iy = yStart2; iy < yEnd2; ++iy) {
        for (int iz = 2; iz != NZ - 2; ++iz) {
            for (int ix = 2; ix != NX - 2; ++ix) {
                if (iy <= subStart + 2 && (ix == 2 || ix == NX - 3 || iz == 2 || iz == NZ - 3)) continue;
                bool p0 = grid[iy][iz][ix] >= ISO;
                u32 base = (u32)(ix | (iy * 32) | (iz * 4096));
                if (p0 != (grid[iy][iz][ix+1] >= ISO) && vIdx[iy][iz][ix] && vIdx[iy-1][iz][ix] && vIdx[iy-1][iz-1][ix] && vIdx[iy][iz-1][ix]) {
                    if (3800 > quadCount) s_quadList[quadCount++] = base;
                }
                if (p0 != (grid[iy+1][iz][ix] >= ISO) && vIdx[iy][iz][ix] && vIdx[iy][iz][ix-1] && vIdx[iy][iz-1][ix-1] && vIdx[iy][iz-1][ix]) {
                    if (3800 > quadCount) s_quadList[quadCount++] = base | 131072u;
                }
                if (p0 != (grid[iy][iz+1][ix] >= ISO) && vIdx[iy][iz][ix] && vIdx[iy-1][iz][ix] && vIdx[iy-1][iz][ix-1] && vIdx[iy][iz][ix-1]) {
                    if (3800 > quadCount) s_quadList[quadCount++] = base | 262144u;
                }
            }
        }
    }
    if (quadCount == 0) return;

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 142, 54, 10, 255 });
    GX_SetNumTevStages(2);
    // Stage 0: Deep shadow tint (K0) + diffuse lighting (RASC)
    GX_SetTevKColor(GX_KCOLOR0, (GXColor){ 26, 10, 2, 255 });
    GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ONE, GX_CC_RASC, GX_CC_KONST);
    GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    // Stage 1: Squared specular sheen (RASC * RASC * K1) on lit wave crests
    GX_SetTevKColor(GX_KCOLOR1, (GXColor){ 78, 38, 14, 255 });
    GX_SetTevKColorSel(GX_TEVSTAGE1, GX_TEV_KCSEL_K1);
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_RASC, GX_CC_RASC, GX_CC_ZERO);
    GX_SetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVREG0);
    GX_SetNumTevStages(3);
    GX_SetTevKColorSel(GX_TEVSTAGE2, GX_TEV_KCSEL_K1);
    GX_SetTevSwapMode(GX_TEVSTAGE2, GX_TEV_SWAP0, GX_TEV_SWAP0);
    GX_SetTevOrder(GX_TEVSTAGE2, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL);
    GX_SetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_C0, GX_CC_KONST, GX_CC_CPREV);
    GX_SetTevColorOp(GX_TEVSTAGE2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);

    GX_Begin(GX_QUADS, GX_VTXFMT0, quadCount * 4);
    for (int q = 0; q != quadCount; ++q) {
        u32 code = s_quadList[q];
        int ix = code & 31;
        int iy = (code >> 5) & 127;
        int iz = (code >> 12) & 31;
        if (code & 131072u) {
            emitSN(ix, iy, iz); emitSN(ix-1, iy, iz); emitSN(ix-1, iy, iz-1); emitSN(ix, iy, iz-1);
        } else if (code & 262144u) {
            emitSN(ix, iy, iz); emitSN(ix, iy-1, iz); emitSN(ix-1, iy-1, iz); emitSN(ix-1, iy, iz);
        } else {
            emitSN(ix, iy, iz); emitSN(ix, iy-1, iz); emitSN(ix, iy-1, iz-1); emitSN(ix, iy, iz-1);
        }
    }
    GX_End();

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetNumTevStages(1);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 255, 255, 255 });
    tevFluidDrawHudText("TEV SURFACE NETS  B: XRAY  1: TGA  2: HUD", 24.0f, 438.0f, 2.0f, 160, 160, 160);
}
