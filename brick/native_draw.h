// Native drawing for a module's plugin: what a game draws, handed to the GPU directly rather than as the PlayStation's
// packets, at the picture's size (Panel::picture()) and in order with the game's own drawing (psx_gpu.cpp, on its render
// thread). Polygons with their true depths, light added, shadows, flat polygons; a static world as a mesh kept on the GPU,
// moved by its camera in a vertex shader; a sky; fog; a colour over what's drawn. A frame's corners are VRAM pixels (the
// draw offset included); a world's are in its own units.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// The frame now going to the GPU is 3D whose traced depths are true (perspective-correct in the scene), or not (2D laid
// out through the GTE: a select screen's portraits), its depths then only an order.
extern "C" void deadstation_scene_perspective(int on);
// Told each triangle the GPU takes from the game's packets, before it's drawn: its packet's guest address (a module tagging
// polygons by what drew them). nullptr: none.
extern "C" void (*psx_gpu_triangle_source_hook)(uint32_t addr);

// A plugin's polygons in bulk: one block to the render thread rather than three queued calls each. Corners in VRAM pixels
// (the draw offset included) with their true depths; drawn as the GPU's shaded textured triangles with the current draw area.
struct DeadstationTriangle
{
	float x[3], y[3], z[3];
	uint32_t rgb[3];
	uint16_t uv[3];
	uint16_t page, clut;
	uint8_t raw, semi;		// semi: 0 none, 1 + the blend mode
	// How far behind what lies over it, in 32s of depth (negative: in front), for a game that layers polygons by the order it draws them rather than where they are: tested and
	// written that much farther off, seen where it is. So what was laid over a surface stays over it though that surface comes up through it here and there.
	int8_t layer;
};
extern "C" void deadstation_triangles(const DeadstationTriangle *triangles, size_t count);

// semi for a solid polygon in the order it's given among others (a model whose decals lie on its panels as the game ordered them): tested
// against the depth, none written; then deadstation_depth_only writes theirs, for what's drawn after.
constexpr uint8_t DeadstationPainted = 0x81;

// Light a plugin adds to the frame so far: untextured, in full colour, each corner its own 0xBBGGRR, added to what is
// there. z: its true depth, behind what's nearer; 0 (or left out): none, over everything, where it is. One block to the
// render thread and one draw there. Corners as above; a frame not in a scene draws none.
struct DeadstationGlow
{
	float x[3], y[3];
	uint32_t rgb[3];
	float z[3];
};
extern "C" void deadstation_glows(const DeadstationGlow *glows, size_t count);
// A soft spot of light for those: brightest at (x, y), nothing at its edge, halfWidth and halfHeight from it; round (8
// triangles) from roundFrom across, smaller as 4 (its shape too small to be seen); at depth z
inline void deadstation_glow_spot(std::vector<DeadstationGlow>& to, float x, float y, float halfWidth, float halfHeight, uint32_t rgb,
		float z = 0.f, float roundFrom = 3.f)
{
	static constexpr float Round[9][2] = { { 1, 0 }, { 0.707f, 0.707f }, { 0, 1 }, { -0.707f, 0.707f }, { -1, 0 }, { -0.707f, -0.707f }, { 0, -1 }, { 0.707f, -0.707f }, { 1, 0 } };
	const int step = halfWidth >= roundFrom ? 1 : 2;
	for (int k = 0; k < 8; k += step)
	{
		const float *a = Round[k], *b = Round[k + step];
		to.push_back({ { x, x + a[0] * halfWidth, x + b[0] * halfWidth }, { y, y + a[1] * halfHeight, y + b[1] * halfHeight }, { rgb, 0, 0 }, { z, z, z } });
	}
}
// A shadow on what's drawn: each spot once (the stencil), tested against the depth. darken: what's there times 128 + the
// polygons' colour, in 255ths, as the PlayStation's shadows halve it (the last polygon's first corner's: one colour a call); else no
// colour at all, it only marks the stencil. A colour with DeadstationShadowKeep: what's there times the colour itself, in 255ths (a
// shadow darker than half).
constexpr uint32_t DeadstationShadowKeep = 0x80000000u;
extern "C" void deadstation_shadows(const DeadstationGlow *polygons, size_t count, int darken);
// A shadow shaded across: what's there times each corner's colour (in 255ths, spread across the polygon), each spot once, by the first
// polygon over it (none where a shadow has darkened it already this frame), tested against the depth. Its polygons each a blend only
// where they darken: the rest of a pile of them over a spot are left out before they're shaded.
extern "C" void deadstation_shadows_shaded(const DeadstationGlow *polygons, size_t count);
// Polygons' depths alone, no colour: what's drawn after is tested against them (after DeadstationPainted ones)
extern "C" void deadstation_depth_only(const DeadstationGlow *polygons, size_t count);
// Flat polygons in their rgb, over what's there, no depth
extern "C" void deadstation_flat(const DeadstationGlow *polygons, size_t count);

// A colour over everything drawn from now on, red, green and blue in 256ths (a raw texture is treated as modulated by it): a
// light over a whole scene, which the plugin turns on where it starts and back to 256, 256, 256 where it stops, so what's
// drawn over the scene keeps its own colours. In order with what's drawn.
extern "C" void deadstation_tint(int r, int g, int b);

// A world as a mesh: a game's static polygons, given once and kept in a buffer on the GPU in the world's own units, the camera moving them in a vertex shader. No polygon is projected
// on the CPU, none dropped for crossing the camera (the GPU clips it), none sent again each frame. Each cell of the world's a run of it, for what's in view to be drawn.
struct DeadstationWorldTriangle
{
	int16_t p[3][3];		// x, y, z
	uint8_t uv[3][2];
	uint8_t rgb[3][3];
	uint16_t page, clut;
	uint8_t raw, twoSided;
	int8_t layer;			// (DeadstationTriangle's)
	uint16_t cell;
	int16_t nudge;			// and this much more, in units of depth: one of two polygons lying in the same place
	uint16_t light[3][2];	// each corner's place in the module's image 0, in 65536ths of its width and height (a light map's, say): its shaders' location 3
};
struct DeadstationWorldCamera
{
	float r[9], t[3];		// world to view
	float ofx, ofy, h;		// the view on the game's screen: x = ofx + h * view x / view z
	float drawX, drawY;		// and the screen in VRAM
};
extern "C" void deadstation_world_load(const DeadstationWorldTriangle *triangles, size_t count, unsigned cells);
// The same without the wait, for another mesh while one's being drawn: made ready beside it (most of it on a thread of its own; its textures as VRAM
// has them now, so after they're loaded), asked after, and then the one drawn from that point on. The triangles are the caller's to keep as they are until it's ready.
// One at a time: asked for again, the one before is dropped once it's done.
extern "C" void deadstation_world_load_ahead(const DeadstationWorldTriangle *triangles, size_t count, unsigned cells);
extern "C" int deadstation_world_ahead_ready(void);
extern "C" void deadstation_world_show(void);
// The cells (ascending), lit by the tint (deadstation_tint), in order with what's drawn.
// parts: 1 what's solid, 2 what's cut out, near to far; with 4, the camera is mirrored (a reflection: r's determinant negative), its polygons' fronts wound the other way; with 8, only its depth is drawn, no colour;
// with 16, what's as near as the depth already there is mixed over the colour by the alpha its fragment shader gives (the depth and the mask bit left as they are). The cells near to far. (Solid first and the sky next, for what's behind it to cost nothing; then what's cut out.)
extern "C" void deadstation_world_draw(const DeadstationWorldCamera *camera, const uint16_t *cells, size_t count, int parts);
// Kinds of the mesh left out, by bit (0 solid, 1 cut out, 2 and 3 the same two-sided, 4 and 5 solid edges): a module measuring what each costs the GPU
extern int deadstation_world_skip;
// Where in VRAM (x, y, w, h, each) the game loads other texels while the mesh is drawn (an animated texture). Given before such a load: what's there
// now says nothing about what's cut out of them later.
extern "C" void deadstation_world_animated(const int16_t *rects, size_t count);
// A module's own shaders for its world, for lighting it its own way: SPIR-V, given before the first frame (deadstation_module_start). They take what the SDK's take, and the same push constants
// (shaders/psx_gpu_world.vert), with float numbers[DeadstationWorldNumbers] after them, whatever the module wants them to mean. vert: for all of the world's polygons, in place of the SDK's. solidVert,
// solidFrag, solidEdgeFrag (all or none; the fragment ones as psx_gpu_world_opaque.frag and psx_gpu_world_edge.frag): for what's solid, while deadstation_world_numbers says so.
constexpr int DeadstationWorldNumbers = 28;
struct DeadstationWorldShaders
{
	const uint32_t *vert;
	size_t vertBytes;
	const uint32_t *solidVert;
	size_t solidVertBytes;
	const uint32_t *solidFrag;
	size_t solidFragBytes;
	const uint32_t *solidEdgeFrag;
	size_t solidEdgeFragBytes;
};
extern "C" void deadstation_world_shaders(const DeadstationWorldShaders *shaders);
// A module's own data for its world's shaders, two images: 0 RGBA8 at binding 5, sampled filtered and clamped (lights' volumes, say); 1 RGBA32F at
// binding 6, to texelFetch (a table). Their sizes given before the first frame, as the shaders are (else 1 x 1); zeros until written. A part of one
// written: its texels, 4 bytes each for 0, 16 for 1, row by row, copied; what's drawn from then on (and what this frame's scene drew before it) reads it.
extern "C" void deadstation_world_data_size(int image, int w, int h);
extern "C" void deadstation_world_data(int image, int x, int y, int w, int h, const void *texels);
// The numbers for what's drawn from now on: solid for the mesh's solid polygons, others for what's cut out and solid quads (nullptr: zeros; what's added or blended has zeros). ownSolid: what's solid
// drawn with the module's solid shaders.
extern "C" void deadstation_world_numbers(const float *solid, const float *others, int ownSolid);
// A sky: a mesh of its own, seen from where the camera is whatever its place. page 0xFFFF: no texture, its colour as it is.
extern "C" void deadstation_world_sky_load(const DeadstationWorldTriangle *triangles, size_t count);
extern "C" void deadstation_world_sky(const DeadstationWorldCamera *camera);
// What moves or changes each frame, as quads in the world (two triangles: 0 1 2, 1 3 2), drawn with the camera the mesh is. semi: 0 solid, 1 + a blend mode, over what's drawn, none of its
// depth written. Solid ones are drawn with the mesh's solid numbers and the module's solid shaders while deadstation_world_numbers says so (ownSolid; what has
// transparent texels by its solidEdgeFrag, which then leaves them out itself), else with the others' numbers and the SDK's.
struct DeadstationWorldQuad
{
	int16_t p[4][3];
	uint8_t uv[4][2];
	uint8_t rgb[4][3];
	uint16_t page, clut;
	uint8_t raw, semi;		// raw: bit 0 the texture as it is (the corners' colour unused); bit 1 no texture, the corners' colour alone (128 as
							// is; page, clut and uv unused): solid unless semi. semi: 0 solid, else 1 + the PlayStation's blend mode
	int8_t layer;
};
extern "C" void deadstation_world_quads(const DeadstationWorldCamera *camera, const DeadstationWorldQuad *quads, size_t count);
// Fog on what's drawn from now on through the mesh and bulk polygons: amount = most * sqrt((z - near) / (far - near)). most 0: none.
extern "C" void deadstation_fog(float nearZ, float farZ, float most, float r, float g, float b);
// What's about to be drawn covers the whole frame, so the last one in its place needn't be read in first: this colour, for whatever it leaves
extern "C" void deadstation_scene_whole(float r, float g, float b);
