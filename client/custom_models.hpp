#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace sampde::custom_models
{
void init();
void ensureRegistered();
bool isValidModel(int32_t model);
bool hasModelAsset(int32_t model);
const uint8_t* modelInfo(uint32_t model, size_t* maxSize = nullptr);
const uint8_t* colModel(uint32_t model, size_t* maxSize = nullptr);
std::string modelName(int32_t model);
}
