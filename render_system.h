#pragma once
#include <gccore.h>

struct StorageDevice {
    char root[16];
    char label[40];
};

void renderSystemInit();
int  renderSystemScanStorages(StorageDevice* outDevs, int maxDevs);
void renderSystemSet3D(Mtx view);
void renderSystemSet2D(float width, float height);
bool renderSystemExportTGA(Mtx view, int outW, int outH, int& shotIdx, const char* rootPrefix);
