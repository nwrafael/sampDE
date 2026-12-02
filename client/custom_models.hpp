#pragma once

#include <cstddef>
#include <cstdint>

namespace sampde::custom_models
{
void init();
void ensureRegistered();
bool isValidModel(int32_t model);
void ensureDrawDistance(int32_t model, float drawDist);
void restoreDrawDistances();
const uint8_t* modelInfo(uint32_t model, size_t* maxSize = nullptr);
const uint8_t* colModel(uint32_t model, size_t* maxSize = nullptr);
}
