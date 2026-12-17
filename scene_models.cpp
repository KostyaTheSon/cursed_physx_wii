#include <malloc.h>
#include <cstring>
#include "scene_models.h"
#include <cmath>

static void emitQuad(float x0, float y0, float z0,
                     float x1, float y1, float z1,
                     float x2, float y2, float z2,
                     float x3, float y3, float z3,
                     float nx, float ny, float nz,
                     u8 r, u8 g, u8 b) {
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
        GX_Position3f32(x0, y0, z0); GX_Normal3f32(nx, ny, nz); GX_Color4u8(r, g, b, 255);
        GX_Position3f32(x1, y1, z1); GX_Normal3f32(nx, ny, nz); GX_Color4u8(r, g, b, 255);
        GX_Position3f32(x2, y2, z2); GX_Normal3f32(nx, ny, nz); GX_Color4u8(r, g, b, 255);
        GX_Position3f32(x3, y3, z3); GX_Normal3f32(nx, ny, nz); GX_Color4u8(r, g, b, 255);
    GX_End();
}

static u8* s_basinDL = nullptr;
static u32 s_basinDLSize = 0;

void sceneDrawBasin(Mtx view) {
    GX_LoadPosMtxImm(view, GX_PNMTX0);
    if (!s_basinDL) {
        constexpr u32 DL_SIZE = 4096;
        s_basinDL = (u8*)memalign(32, DL_SIZE);
        memset(s_basinDL, 0, DL_SIZE);
        DCInvalidateRange(s_basinDL, DL_SIZE);
        GX_BeginDispList(s_basinDL, DL_SIZE);
        const float w = 1.05f, h = 0.75f, t = 0.12f;
        emitQuad(-w-t, -h,  w+t,  w+t, -h,  w+t,  w+t, 0.0f,  w+t, -w-t, 0.0f,  w+t,  0, 0,  1, 240, 240, 240);
        emitQuad( w+t, -h, -w-t, -w-t, -h, -w-t, -w-t, 0.0f, -w-t,  w+t, 0.0f, -w-t,  0, 0, -1, 210, 210, 210);
        emitQuad(-w-t, -h, -w-t, -w-t, -h,  w+t, -w-t, 0.0f,  w+t, -w-t, 0.0f, -w-t, -1, 0,  0, 225, 225, 225);
        emitQuad( w+t, -h,  w+t,  w+t, -h, -w-t,  w+t, 0.0f, -w-t,  w+t, 0.0f,  w+t,  1, 0,  0, 225, 225, 225);
        emitQuad(-w-0.03f, -h+0.05f, -w-0.03f,  w+0.03f, -h+0.05f, -w-0.03f,  w+0.03f, -h+0.05f,  w+0.03f, -w-0.03f, -h+0.05f,  w+0.03f,  0, 1, 0, 245, 245, 245);
        emitQuad(-w-t, 0,  w,    w+t, 0,  w,    w+t, 0,  w+t, -w-t, 0,  w+t, 0, 1, 0, 255, 255, 255);
        emitQuad(-w-t, 0, -w-t,  w+t, 0, -w-t,  w+t, 0, -w,   -w-t, 0, -w,   0, 1, 0, 255, 255, 255);
        emitQuad(-w-t, 0, -w,   -w,   0, -w,   -w,   0,  w,   -w-t, 0,  w,   0, 1, 0, 255, 255, 255);
        emitQuad( w,   0, -w,    w+t, 0, -w,    w+t, 0,  w,    w,   0,  w,   0, 1, 0, 255, 255, 255);
        s_basinDLSize = GX_EndDispList();
        DCFlushRange(s_basinDL, s_basinDLSize);
    }
    GX_CallDispList(s_basinDL, s_basinDLSize);
}

static u8* s_sphereDL = nullptr;
static u32 s_sphereDLSize = 0;

void sceneDrawSphere(Mtx view, float cx, float cy, float cz, float radius) {
    if (!s_sphereDL) {
        constexpr u32 DL_SIZE = 131072;
        s_sphereDL = (u8*)memalign(32, DL_SIZE);
        memset(s_sphereDL, 0, DL_SIZE);
        DCInvalidateRange(s_sphereDL, DL_SIZE);
        GX_BeginDispList(s_sphereDL, DL_SIZE);
        const int stacks = 36, slices = 52;
        for (int i = 0; i != stacks; ++i) {
            float lat0 = (float)M_PI * (-0.5f + (float)i / stacks);
            float lat1 = (float)M_PI * (-0.5f + (float)(i + 1) / stacks);
            GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, (slices + 1) * 2);
            for (int j = 0; j <= slices; ++j) {
                float lng = 2.0f * (float)M_PI * (float)j / slices;
                float x = cosf(lng), z = sinf(lng);
                float nx0 = x * cosf(lat0), ny0 = sinf(lat0), nz0 = z * cosf(lat0);
                GX_Position3f32(nx0, ny0, nz0); GX_Normal3f32(nx0, ny0, nz0); GX_Color4u8(238, 198, 188, 255);
                float nx1 = x * cosf(lat1), ny1 = sinf(lat1), nz1 = z * cosf(lat1);
                GX_Position3f32(nx1, ny1, nz1); GX_Normal3f32(nx1, ny1, nz1); GX_Color4u8(238, 198, 188, 255);
            }
            GX_End();
        }
        s_sphereDLSize = GX_EndDispList();
        DCFlushRange(s_sphereDL, s_sphereDLSize);
    }
    Mtx scaleM, transM, model, mv;
    guMtxScale(scaleM, radius, radius, radius);
    guMtxTrans(transM, cx, cy, cz);
    guMtxConcat(transM, scaleM, model);
    guMtxConcat(view, model, mv);
    GX_LoadPosMtxImm(mv, GX_PNMTX0);
    GX_CallDispList(s_sphereDL, s_sphereDLSize);
}

void sceneDrawPoolSurface(Mtx view, float poolY) {
    GX_LoadPosMtxImm(view, GX_PNMTX0);
    emitQuad(-1.02f, poolY, -1.02f,
              1.02f, poolY, -1.02f,
              1.02f, poolY,  1.02f,
             -1.02f, poolY,  1.02f,
              0.0f,  1.0f,   0.0f,
              135, 42, 10);
}

void sceneDrawPhysXWatermark() {
    // Classic NVIDIA green X-emblem in top-right corner (640x480 ortho)
    emitQuad(555, 24, 0,  565, 24, 0,  605, 64, 0,  595, 64, 0,  0, 0, 1,  118, 185, 0);
    emitQuad(595, 24, 0,  605, 24, 0,  565, 64, 0,  555, 64, 0,  0, 0, 1,  118, 185, 0);
}