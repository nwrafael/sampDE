#pragma once

#include <cstdint>

namespace sampde::preview
{
// Game thread.
void reset();
void release(uint16_t slotId);
void* getTexture(uint16_t slotId, uint16_t model, float rotX, float rotY, float rotZ, float zoom, int16_t col1, int16_t col2,
	float width, float height);
}
