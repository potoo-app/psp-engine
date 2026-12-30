#pragma once

#include <stdint.h>

#include "potoo/potoo_engine.h"

// For potoo_engine.cpp, on its thread. manager is the MetalRenderManager.

// Copies the picture on the GPU when somebody waits for one. Call it in a frame, once the backbuffer is drawn.
void PotooShareFrame(void *manager);
// Returns once no copy is under way. Call it when the render manager is gone.
void PotooShareEnd();
