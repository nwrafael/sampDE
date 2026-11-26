#pragma once

#include <cstdint>

namespace sampde::custom_models
{
void init();
void ensureRegistered();
bool isValidModel(int32_t model);
}
