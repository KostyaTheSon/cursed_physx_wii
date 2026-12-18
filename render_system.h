#pragma once
#include <gccore.h>

void renderSystemInit();
void renderSystemSet3D(Mtx view);
void renderSystemSet2D(float width, float height);
bool renderSystemExportPPM(Mtx view, int outW, int outH, int& shotIdx);
