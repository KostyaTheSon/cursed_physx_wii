#pragma once
#include <gccore.h>

void tevFluidReset();
void tevFluidStep(int frame);
void tevFluidDraw(Mtx view);
float tevFluidGetPoolHeight();
void tevFluidUpdateTEV();
