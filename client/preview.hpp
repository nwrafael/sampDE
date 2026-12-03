#pragma once

#include <cstdint>

namespace sampde::preview
{
// Game thread.
void reset();
void tickFrame();
void release(uint16_t slotId);
void setRootSet(uint8_t* obj, bool enable);
void* getTexture(uint16_t slotId, uint16_t model, float rotX, float rotY, float rotZ, float zoom, int16_t col1, int16_t col2);
}
