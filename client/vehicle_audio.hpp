#pragma once

#include <cstdint>

// Pure-logic isolation guards for GTA SA DE's CAEVehicleAudioEntity (shared with unit tests).
//
// Remote players are instantiated as CPlayerPed with m_nPedType = PEDTYPE_PLAYER2 (1).
// Without isolation, CAEVehicleAudioEntity::Service treats remote-driven vehicles as player-driven
// (driver->m_nPedType <= 1), overwriting the single global s_pPlayerDriver / s_pPlayerAttachedForRadio /
// s_pVehicleAudioSettingsForRadio state, evicting the local vehicle's engine bank from slot 40 (0x28),
// and retuning or shutting down the local player's radio whenever a remote vehicle streams in or exits.
namespace sampde::audio
{
constexpr int32_t PedTypePlayer1 = 0;
constexpr int32_t PedTypePlayer2 = 1;
constexpr int32_t PedTypeCivMale = 4;

constexpr bool shouldMaskRemoteDriverForAudio(const void* driver, const void* localPed, int32_t pedType) noexcept
{
	return driver != nullptr && localPed != nullptr && driver != localPed
		&& pedType >= PedTypePlayer1 && pedType <= PedTypePlayer2;
}

constexpr bool shouldSuppressRemoteRadioShutdown(bool processingRemotePed) noexcept
{
	return processingRemotePed;
}
}
