// The port layer on a PC build (tools/build-pc.sh): a module's development build, run headless with PSXRecomp's debug
// server (tools/run-pc.sh), for captures, routes and disassembly. Nothing of the handheld's: the runtime draws the
// PlayStation's own picture with its software renderer, so the native drawing calls do nothing here and a module's settings
// are the game's defaults. The calls are the same as the handheld's (brick/native_draw.h, psx_sdk.h), so a module builds
// for both unchanged.
#include "../brick/native_draw.h"
#include "../brick/psx_sdk.h"

extern "C" {
void deadstation_scene_perspective(int) {}
void (*psx_gpu_triangle_source_hook)(uint32_t) = nullptr;
void deadstation_triangles(const DeadstationTriangle *, size_t) {}
void deadstation_glows(const DeadstationGlow *, size_t) {}
void deadstation_shadows(const DeadstationGlow *, size_t, int) {}
void deadstation_depth_only(const DeadstationGlow *, size_t) {}
void deadstation_flat(const DeadstationGlow *, size_t) {}
void deadstation_tint(int, int, int) {}
void deadstation_world_load(const DeadstationWorldTriangle *, size_t, unsigned) {}
void deadstation_world_load_ahead(const DeadstationWorldTriangle *, size_t, unsigned) {}
int deadstation_world_ahead_ready(void) { return 1; }
void deadstation_world_show(void) {}
void deadstation_world_draw(const DeadstationWorldCamera *, const uint16_t *, size_t, int) {}
void deadstation_world_animated(const int16_t *, size_t) {}
void deadstation_world_shaders(const DeadstationWorldShaders *) {}
void deadstation_world_data_size(int, int, int) {}
void deadstation_world_data(int, int, int, int, int, const void *) {}
void deadstation_world_numbers(const float *, const float *, int) {}
void deadstation_world_sky_load(const DeadstationWorldTriangle *, size_t) {}
void deadstation_world_sky(const DeadstationWorldCamera *) {}
void deadstation_world_quads(const DeadstationWorldCamera *, const DeadstationWorldQuad *, size_t) {}
void deadstation_fog(float, float, float, float, float, float) {}
void deadstation_scene_whole(float, float, float) {}
const uint16_t *deadstation_vram_view(void) { return nullptr; }
void deadstation_live_settings(bool (*)(const char *, const char *)) {}
}
int deadstation_world_skip = 0;
