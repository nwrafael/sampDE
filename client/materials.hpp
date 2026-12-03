#pragma once

#include <cstdint>
#include <string>

namespace sampde::materials
{
constexpr uint8_t MaxSlots = 16;

struct Slot
{
	enum class Type : uint8_t { None, Texture, Text };
	Type type = Type::None;
	uint16_t model = 0;
	std::string txd, tex;
	uint32_t abgr = 0;
	uint8_t materialSize = 90;
	std::string font = "Arial";
	uint8_t fontSize = 24;
	bool bold = false;
	uint32_t fontArgb = 0xFFFFFFFF;
	uint32_t bgArgb = 0;
	uint8_t align = 0;
	std::string text;
};

void init();
void reset();
bool isReady();
bool apply(uint8_t* objPtr, uint8_t index, const Slot& slot);

uint8_t* loadObject(const wchar_t* path);
uint8_t* resolveModelAsset(uint16_t model, uint8_t** outActorClass = nullptr);
bool ensureModelAssetResident(uint16_t model);
bool vehicleColor(int16_t colorId, float outLinearRgba[4]);
void applyMeshColorMult(uint8_t* meshComp, int32_t index, const float linearRgba[4]);
bool isStaticMesh(const uint8_t* obj);
uint8_t* staticMeshCompClass();
bool isA(const uint8_t* obj, const uint8_t* cls);
uint64_t makeName(const wchar_t* s);
std::string nameStr(uint64_t fn);
uint8_t* createBgTexture(int w, int h);
void updateBgTexture(uint8_t* tex, int w, int h, const uint32_t* bgraPixels);
void freeMem(void* ptr);
}
