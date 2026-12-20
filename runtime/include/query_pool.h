// The title's occlusion test pool: 2048 D3D queries in a table at *0x832810A4 (32 bytes a slot:
// +0 u64 frame stamp, +8 query, +12 object, +16 pending, +24 visible, +28 stale). A test
// (sub_8285E600) takes the next slot that is not pending; with none free it returns without
// testing. The poll (sub_82848260, twice a frame) frees the slots whose result is in memory and
// sets the object's visible bit (object + 232 bit 11).
#pragma once
#include <algorithm>
#include <cstdint>

constexpr uint32_t kQueryPoolSlots = 2048;

// True while the free slots cannot hold the coming frame's tests: as many as the frame before ran,
// plus 1/8 and 16 for growth.
inline bool QueryPoolShort(uint32_t pending, uint32_t testsLastFrame)
{
    const uint32_t need = std::min(testsLastFrame + testsLastFrame / 8 + 16, kQueryPoolSlots);
    return kQueryPoolSlots - std::min(pending, kQueryPoolSlots) < need;
}
