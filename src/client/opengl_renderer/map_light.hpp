#pragma once

#include <framebuffer.hpp>
#include <glsl_program.hpp>
#include <polygon_buffer.hpp>
#include <texture.hpp>

#include "../../fwd.hpp"
#include "../../map_loader.hpp"
#include "../../rendering_context.hpp"
#include "fwd.hpp"

namespace PanzerChasm
{

class MapLight final
{
public:
	MapLight(
		const GameResourcesConstPtr& game_resources,
		const RenderingContextGL& rendering_context,
		bool use_hd_dynamic_lightmap );
	~MapLight();

	void SetMap( const MapDataConstPtr& map_data );

	void Update( const MapState& map_state );

	// Remove light from baked lightmaps, because its model is destroyed (e.g. broken lamp).
	// Light island in lightmaps is erased and overlapping lights are re-drawn there, using
	// pre-cached shadowmaps. Flags of already extinguished lights from "map_state" are used
	// to skip them.
	void ExtinguishLight( unsigned int light_index, const MapState& map_state );

	void GetStaticWallLightmapCoord( unsigned int static_wall_index, unsigned char* out_coord_xy ) const;
	void GetDynamicWallLightmapCoord( unsigned int dynamic_wall_index, unsigned char* out_coord_xy ) const;

	const r_Texture& GetFullbrightLightmapDummy() const;
	const r_Texture& GetFloorLightmap() const;
	const r_Texture& GetWallsLightmap() const;

private:
	struct WallVertex
	{
		short pos[2]; // 8.8 format
		unsigned char lightmap_coord_xy[2];
		char normal[2];
	};

	SIZE_ASSERT( WallVertex, 8u );

	// Island of one static light in lightmaps: scissored shadowmap region, which covers
	// the whole light influence. Shadowmap of this region is cached at map start, and can
	// be used to re-draw light in island after extinguishing of another light.
	struct LightIsland
	{
		bool baked= false; // Light is added to base lightmaps ( power > 1 ).

		// Island bounds in shadowmap/ floor lightmap texels (they have the same size).
		int texel_x0= 0, texel_y0= 0, texel_x1= 0, texel_y1= 0; // [ x0, x1 ) x [ y0, y1 ), clamped to texture bounds.

		// Transform from world coordinates to cached shadowmap texture coordinates.
		m_Vec2 shadow_uv_scale, shadow_uv_offset;

		const r_Texture* shadow_texture= nullptr;

		// Lights, floor lightmap quad of which intersects this island. They must be
		// re-drawn in island after extinguishing of this light.
		std::vector<unsigned int> floor_overlap_lights;
	};

private:
	void PrepareMapWalls( const MapData& map_data );
	void PrepareLightIslands( const MapData& map_data );
	void PrepareWallLights( const MapData& map_data );
	void UpdateLightOnDynamicWalls( const MapState& map_state );

	// Returns true if static light is marked as extinguished in the map state.
	bool IsLightExtinguished( unsigned int light_index, const std::vector<bool>& static_lights_extinguished ) const;

	// "island" == nullptr - draw light with full shadowmap (dynamic lights, shadowmap is cleared).
	void DrawFloorLight( const MapData::Light& light, const LightIsland* island );
	void DrawWallsLight(
		const MapData::Light& light,
		const LightIsland* island,
		unsigned int vertex_begin, unsigned int vertex_count );

private:
	const GameResourcesConstPtr game_resources_;
	const bool use_hd_dynamic_lightmap_;

	r_Texture fullbright_lightmap_dummy_;
	r_Texture static_lightmap_;
	r_Texture ambient_lightmap_texture_;

	// Floor
	r_Framebuffer base_floor_lightmap_;
	r_Framebuffer final_floor_lightmap_;

	// Walls
	r_Framebuffer base_walls_lightmap_;
	r_Framebuffer final_walls_lightmap_;

	std::vector<WallVertex> walls_vertices_;
	r_PolygonBuffer walls_vertex_buffer_;
	unsigned int static_walls_first_vertex_= 0u;
	unsigned int dynamic_walls_first_vertex_= 0u;

	// First vertex of reverse normal segment for transparent static wall, or ~0u if wall is not transparent.
	std::vector<unsigned int> static_wall_reverse_first_vertex_;

	// Lights, which affect each wall. Index is static wall index, then dynamic wall index.
	std::vector<std::vector<unsigned int>> wall_lights_;

	// Per light: island bounds and cached shadowmap of island.
	std::vector<LightIsland> light_islands_;
	std::vector<r_Texture> light_shadow_caches_;

	// Shadowmap
	r_Framebuffer shadowmap_;

	// Shaders
	r_GLSLProgram floor_light_pass_shader_;
	r_GLSLProgram floor_ambient_light_pass_shader_;
	r_GLSLProgram walls_light_pass_shader_;
	r_GLSLProgram walls_ambient_light_pass_shader_;

	r_GLSLProgram copy_shader_;
	r_GLSLProgram shadowmap_shader_;

	MapDataConstPtr map_data_;

	std::vector<bool> updated_dynamic_walls_flags_;
};

} // namespace PanzerChasm
