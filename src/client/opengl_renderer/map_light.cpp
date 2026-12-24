#include <algorithm>
#include <cmath>
#include <cstring>

#include <ogl_state_manager.hpp>

#include "../../game_resources.hpp"
#include "../../map_loader.hpp"
#include "../../math_utils.hpp"
#include "../map_state.hpp"

#include "map_light.hpp"

namespace PanzerChasm
{

namespace
{

const float g_full_light_intensity= 0.8f;
const float g_floor_light_scale=        0.5f * g_full_light_intensity / 128.0f;
const float g_walls_light_scale= 1.5f * 0.5f * g_full_light_intensity / 128.0f;

const float g_normal_scale= 126.5f;

const unsigned int g_wall_lightmap_size= 32u;
const Size2 g_walls_lightmap_atlas_size(
	MapData::c_map_size * g_wall_lightmap_size,
	MapData::c_map_size );

const float g_lightmap_clear_color[4u]= { 0.0f, 0.0f, 0.0f, 0.0f };
const GLenum g_gl_state_blend_func[2]= { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };

const r_OGLState g_lightmap_clear_state(
	false, false, false, false,
	g_gl_state_blend_func,
	g_lightmap_clear_color );

const GLenum g_light_pass_blend_func[2]= { GL_ONE, GL_ONE };
const r_OGLState g_light_pass_state(
	true, false, false, false,
	g_light_pass_blend_func );

// Shadowmap UV transform for full shadowmap sampling (dynamic lights, shadowmap is cleared).
const m_Vec2 g_identity_shadow_uv_scale(
	1.0f / float( MapData::c_map_size ), 1.0f / float( MapData::c_map_size ) );
const m_Vec2 g_identity_shadow_uv_offset= m_Vec2( 0.0f, 0.0f );

// Collects indexes of static lights, which affect the wall: distance from the light
// position to the wall segment is not greater than the light outer radius.
void CollectWallLights(
	const MapData& map_data,
	const m_Vec2& vert_pos0, const m_Vec2& vert_pos1,
	std::vector<unsigned int>& out_lights )
{
	for( unsigned int i= 0u; i < map_data.lights.size(); i++ )
	{
		const MapData::Light& light= map_data.lights[i];

		if( light.power <= 1.0f )
			continue;
		if( DistanceToLineSegment( light.pos, vert_pos0, vert_pos1 ) > light.outer_radius )
			continue;

		out_lights.push_back( i );
	}
}

} // namespace

static void CreateFullbrightLightmapDummy( r_Texture& texture, const bool use_hd_dynamic_lightmap )
{
	constexpr unsigned int c_size= 4u;
	unsigned char data[ c_size * c_size * 4u ];
	std::memset( data, use_hd_dynamic_lightmap ? 128u : 255u, sizeof(data) );

	texture=
		r_Texture(
			use_hd_dynamic_lightmap ? r_Texture::PixelFormat::RGBA8 : r_Texture::PixelFormat::R8,
			c_size, c_size,
			data );

	texture.SetFiltration( r_Texture::Filtration::Nearest, r_Texture::Filtration::Nearest );
}

MapLight::MapLight(
	const GameResourcesConstPtr& game_resources,
	const RenderingContextGL& rendering_context,
	const bool use_hd_dynamic_lightmap )
	: game_resources_(game_resources)
	, use_hd_dynamic_lightmap_(use_hd_dynamic_lightmap)
{
	PC_ASSERT( game_resources_ != nullptr );

	CreateFullbrightLightmapDummy( fullbright_lightmap_dummy_, use_hd_dynamic_lightmap_ );

	if( !use_hd_dynamic_lightmap_ )
		return;

	const unsigned int c_hd_lightmap_scale= 4u;

	// Floor
	base_floor_lightmap_=
		r_Framebuffer(
			{ r_Texture::PixelFormat::RGBA8 }, r_Texture::PixelFormat::Unknown,
			c_hd_lightmap_scale * MapData::c_lightmap_size, c_hd_lightmap_scale * MapData::c_lightmap_size );
	final_floor_lightmap_=
		r_Framebuffer(
			{ r_Texture::PixelFormat::RGBA8 }, r_Texture::PixelFormat::Unknown,
			c_hd_lightmap_scale * MapData::c_lightmap_size, c_hd_lightmap_scale * MapData::c_lightmap_size );

	// Walls
	base_walls_lightmap_=
		r_Framebuffer(
			{ r_Texture::PixelFormat::R8 }, r_Texture::PixelFormat::Unknown,
			g_walls_lightmap_atlas_size.Width(), g_walls_lightmap_atlas_size.Height() );
	final_walls_lightmap_=
		r_Framebuffer(
			{ r_Texture::PixelFormat::R8 }, r_Texture::PixelFormat::Unknown,
			g_walls_lightmap_atlas_size.Width(), g_walls_lightmap_atlas_size.Height() );

	// Shadowmap
	shadowmap_=
		r_Framebuffer(
			{ r_Texture::PixelFormat::R8 }, r_Texture::PixelFormat::Unknown,
			c_hd_lightmap_scale * MapData::c_lightmap_size, c_hd_lightmap_scale * MapData::c_lightmap_size );

	// Shaders
	floor_light_pass_shader_.ShaderSource(
		rLoadShader( "light_f.glsl", rendering_context.glsl_version ),
		rLoadShader( "light_v.glsl", rendering_context.glsl_version ) );
	floor_light_pass_shader_.Create();

	floor_ambient_light_pass_shader_.ShaderSource(
		rLoadShader( "ambient_light_f.glsl", rendering_context.glsl_version ),
		rLoadShader( "ambient_light_v.glsl", rendering_context.glsl_version ) );
	floor_ambient_light_pass_shader_.Create();

	walls_light_pass_shader_.ShaderSource(
		rLoadShader( "walls_light_f.glsl", rendering_context.glsl_version ),
		rLoadShader( "walls_light_v.glsl", rendering_context.glsl_version ) );
	walls_light_pass_shader_.SetAttribLocation( "pos", 0 );
	walls_light_pass_shader_.SetAttribLocation( "lightmap_coord", 1 );
	walls_light_pass_shader_.SetAttribLocation( "normal", 2 );
	walls_light_pass_shader_.Create();

	walls_ambient_light_pass_shader_.ShaderSource(
		rLoadShader( "walls_ambient_light_f.glsl", rendering_context.glsl_version ),
		rLoadShader( "walls_light_v.glsl", rendering_context.glsl_version ) );
	walls_ambient_light_pass_shader_.SetAttribLocation( "pos", 0 );
	walls_ambient_light_pass_shader_.SetAttribLocation( "lightmap_coord", 1 );
	walls_ambient_light_pass_shader_.SetAttribLocation( "normal", 2 );
	walls_ambient_light_pass_shader_.Create();

	copy_shader_.ShaderSource(
		rLoadShader( "texture_copy_f.glsl", rendering_context.glsl_version ),
		rLoadShader( "texture_copy_v.glsl", rendering_context.glsl_version ) );
	copy_shader_.Create();

	shadowmap_shader_.ShaderSource(
		rLoadShader( "shadowmap_f.glsl", rendering_context.glsl_version ),
		rLoadShader( "shadowmap_v.glsl", rendering_context.glsl_version ),
		rLoadShader( "shadowmap_g.glsl", rendering_context.glsl_version ) );
	shadowmap_shader_.SetAttribLocation( "pos", 0u );
	shadowmap_shader_.Create();
}

MapLight::~MapLight()
{}

void MapLight::SetMap( const MapDataConstPtr& map_data )
{
	if( map_data == map_data_ )
		return;

	map_data_= map_data;

	if( !use_hd_dynamic_lightmap_ )
	{
		static_lightmap_=
			r_Texture(
				r_Texture::PixelFormat::R8,
				MapData::c_lightmap_size, MapData::c_lightmap_size,
				map_data->lightmap );
		static_lightmap_.SetFiltration( r_Texture::Filtration::Nearest, r_Texture::Filtration::Nearest );

		return;
	}

	PrepareMapWalls( *map_data );
	PrepareLightIslands( *map_data );
	PrepareWallLights( *map_data );

	// Occludders buffer.
	r_PolygonBuffer walls_buffer;
	{
		std::vector<short> vertices;

		for( const MapData::Wall& wall : map_data_->static_walls )
		{
			if( wall.texture_id >= MapData::c_first_transparent_texture_id )
				continue;
			if( map_data_->walls_textures[ wall.texture_id ].file_path[0] == '\0' )
				continue;

			vertices.resize( vertices.size() + 4u );
			short* const v= vertices.data() + vertices.size() - 4u;

			v[0]= static_cast<short>( wall.vert_pos[0].x * 256.0f );
			v[1]= static_cast<short>( wall.vert_pos[0].y * 256.0f );
			v[2]= static_cast<short>( wall.vert_pos[1].x * 256.0f );
			v[3]= static_cast<short>( wall.vert_pos[1].y * 256.0f );
		}

		walls_buffer.VertexData( vertices.data(), vertices.size() * sizeof(short), sizeof(short) * 2u );
		walls_buffer.VertexAttribPointer( 0, 2, GL_SHORT, false, 0 );
		walls_buffer.SetPrimitiveType( GL_LINES );
	}

	base_floor_lightmap_.Bind();
	r_OGLStateManager::UpdateState( g_lightmap_clear_state );
	glClear( GL_COLOR_BUFFER_BIT );

	base_walls_lightmap_.Bind();
	r_OGLStateManager::UpdateState( g_lightmap_clear_state );
	glClear( GL_COLOR_BUFFER_BIT );

	for( unsigned int light_index= 0u; light_index < map_data_->lights.size(); light_index++ )
	{
		const MapData::Light& light= map_data_->lights[ light_index ];

		if( light.power <= 1.0f )
			continue;

		LightIsland& island= light_islands_[ light_index ];

		// Bind and clear shadowmam.
		shadowmap_.Bind();
		r_OGLStateManager::UpdateState( g_lightmap_clear_state );
		glClear( GL_COLOR_BUFFER_BIT );

		// Draw walls into shadowmap.
		shadowmap_shader_.Bind();

		m_Mat4 shadow_scale_mat, shadow_shift_mat, shadow_view_mat, shadow_vertices_scale_mat;
		shadow_scale_mat.Scale( 2.0f / float(MapData::c_map_size) );
		shadow_shift_mat.Translate( m_Vec3( -1.0f, -1.0f, 0.0f ) );
		shadow_vertices_scale_mat.Scale( 1.0f / 256.0f );

		shadow_view_mat= shadow_scale_mat * shadow_shift_mat;

		shadowmap_shader_.Uniform( "view_matrix", shadow_vertices_scale_mat * shadow_view_mat );
		shadowmap_shader_.Uniform( "light_pos", ( m_Vec3( light.pos, 0.0f ) * shadow_view_mat ).xy() );

		const float shadowmap_texel_size= 2.0f / float( shadowmap_.GetTextures().front().Width() );
		shadowmap_shader_.Uniform( "offset", shadowmap_texel_size * 1.5f );

		// Draw occluders with scissor test.
		// We can not just extend polygons in geometry shaer, ising light radius.
		glEnable( GL_SCISSOR_TEST );
		glScissor(
			island.texel_x0, island.texel_y0,
			island.texel_x1 - island.texel_x0, island.texel_y1 - island.texel_y0 );
		walls_buffer.Draw();
		glDisable( GL_SCISSOR_TEST );

		// Cache shadowmap island. It allows to re-draw this light after extinguishing of
		// another light, without shadow re-computation.
		{
			const unsigned int width= island.texel_x1 - island.texel_x0;
			const unsigned int height= island.texel_y1 - island.texel_y0;

			// R8 pixels are one byte wide, but by default rows of pixel data are
			// aligned to 4 bytes. Tight buffers are used here, so alignment must be set to 1.
			glPixelStorei( GL_PACK_ALIGNMENT, 1 );

			std::vector<unsigned char> shadow_data( size_t( width ) * height );
			glReadPixels(
				island.texel_x0, island.texel_y0, width, height,
				GL_RED, GL_UNSIGNED_BYTE, shadow_data.data() );

			glPixelStorei( GL_PACK_ALIGNMENT, 4 );

			glPixelStorei( GL_UNPACK_ALIGNMENT, 1 );

			light_shadow_caches_[ light_index ]=
				r_Texture( r_Texture::PixelFormat::R8, width, height, shadow_data.data() );
			light_shadow_caches_[ light_index ].SetFiltration(
				r_Texture::Filtration::Nearest, r_Texture::Filtration::Nearest );
			light_shadow_caches_[ light_index ].SetWrapMode( r_Texture::WrapMode::Clamp );

			glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );

			island.shadow_texture= &light_shadow_caches_[ light_index ];
		}

		r_OGLStateManager::UpdateState( g_light_pass_state );

		// Add light to floor lightmap.
		base_floor_lightmap_.Bind();
		floor_light_pass_shader_.Bind();
		DrawFloorLight( light, &island );

		// Add light to walls lightmap.
		base_walls_lightmap_.Bind();
		walls_light_pass_shader_.Bind();
		DrawWallsLight( light, &island, 0u, walls_vertices_.size() );
	}

	r_Framebuffer::BindScreenFramebuffer();

	// Update ambient light texture.
	ambient_lightmap_texture_=
		r_Texture(
			r_Texture::PixelFormat::R8,
			MapData::c_map_size, MapData::c_map_size,
			map_data->ambient_lightmap );
	ambient_lightmap_texture_.SetFiltration( r_Texture::Filtration::Nearest, r_Texture::Filtration::Nearest );
}

void MapLight::Update( const MapState& map_state )
{
	if( !use_hd_dynamic_lightmap_ )
		return;

	UpdateLightOnDynamicWalls( map_state );

	const auto gen_light_for_rocket=
	[&]( const MapState::Rocket& rocket, MapData::Light& out_light ) -> bool
	{
		if( rocket.rocket_id >= game_resources_->rockets_description.size() )
			return false;
		if( !game_resources_->rockets_description[ rocket.rocket_id ].Light )
			return false;

		out_light.inner_radius= 0.5f;
		out_light.outer_radius= 1.0f;
		out_light.power= 64.0f;
		out_light.max_light_level= 128.0f;
		out_light.pos= rocket.pos.xy();

		return true;
	};

	const auto gen_light_for_flash=
	[&]( const MapState::LightFlash& flash, MapData::Light& out_light )
	{
		// TODO - calibrate params.
		out_light.outer_radius= 1.7f * ( flash.intensity * 0.6f + 0.4f );
		out_light.inner_radius= 0.5f * out_light.outer_radius;
		out_light.power= 48.0f * flash.intensity;
		out_light.max_light_level= 128.0f;
		out_light.pos= flash.pos;
	};

	const auto gen_light_for_source=
	[&]( const MapState::LightSource& light_source, MapData::Light& out_light )
	{
		out_light.outer_radius= light_source.radius;
		out_light.inner_radius= light_source.radius * 0.25f;
		out_light.power= 4.0f * light_source.intensity;
		out_light.max_light_level= 128.0f;
		out_light.pos= light_source.pos;
	};

	// Approxiamte cone light as set of point lights.
	const unsigned int c_cone_light_circles= 3u;
	const auto gen_lights_for_directed_source=
	[&]( const MapState::DirectedLightSource& light_source, MapData::Light* const out_lights )
	{
		const m_Vec2 dir( std::cos( light_source.direction - Constants::half_pi ), std::sin( light_source.direction - Constants::half_pi ) );

		for( unsigned int i= 0; i < c_cone_light_circles; i++ )
		{
			const float r= float( 1u << i ) / ( 3.0f * float( (1u<<(c_cone_light_circles-1u)) ) );

			out_lights[i].power= 4.0f * light_source.intensity;
			out_lights[i].max_light_level= 128.0f;

			out_lights[i].pos= light_source.pos + light_source.radius * ( 2.0f * r ) * dir;
			out_lights[i].outer_radius= 1.25f * r * light_source.radius;
			out_lights[i].inner_radius= out_lights[i].outer_radius * 0.5f;
		}
	};

	// Clear shadowmap.
	shadowmap_.Bind();
	r_OGLStateManager::UpdateState( g_lightmap_clear_state );
	glClear( GL_COLOR_BUFFER_BIT );

	// Draw to floor lightmap.
	final_floor_lightmap_.Bind();

	{ // Copy base floor lightmap.
		r_OGLStateManager::UpdateState( g_lightmap_clear_state );
		copy_shader_.Bind();
		base_floor_lightmap_.GetTextures().front().Bind(0);
		copy_shader_.Uniform( "tex", 0 );
		glDrawArrays( GL_TRIANGLES, 0, 6 );
	}

	{ // Mix with ambient light texture.
		r_OGLStateManager::UpdateState( g_light_pass_state );
		floor_ambient_light_pass_shader_.Bind();
		ambient_lightmap_texture_.Bind(0);
		floor_ambient_light_pass_shader_.Uniform( "tex", 0 );

		glBlendEquation( GL_MAX );
		glDrawArrays( GL_TRIANGLES, 0, 6 );
		glBlendEquation( GL_FUNC_ADD );
	}

	{ // Dynamic lights.
		r_OGLStateManager::UpdateState( g_light_pass_state );
		floor_light_pass_shader_.Bind();

		for( const MapState::RocketsContainer::value_type& rocket_value : map_state.GetRockets() )
		{
			MapData::Light light;
			if( gen_light_for_rocket( rocket_value.second, light ) )
				DrawFloorLight( light, nullptr );
		}
		for( const MapState::LightFlash& light_flash : map_state.GetLightFlashes() )
		{
			MapData::Light light;
			gen_light_for_flash( light_flash, light );
			DrawFloorLight( light, nullptr );
		}
		for( const MapState::LightSourcesContainer::value_type& light_source_value : map_state.GetLightSources() )
		{
			MapData::Light light;
			gen_light_for_source( light_source_value.second, light );
			DrawFloorLight( light, nullptr );
		}
		for( const MapState::DirectedLightSourcesContainer::value_type& directed_light_source_value : map_state.GetDirectedLightSources() )
		{
			MapData::Light lights[ c_cone_light_circles ];
			gen_lights_for_directed_source( directed_light_source_value.second, lights );
			for( const MapData::Light& light : lights )
				DrawFloorLight( light, nullptr );
		}
	}

	// Draw to walls lightmap.
	final_walls_lightmap_.Bind();

	{ // Copy base walls lightmap.
		r_OGLStateManager::UpdateState( g_lightmap_clear_state );
		copy_shader_.Bind();
		base_walls_lightmap_.GetTextures().front().Bind(0);
		copy_shader_.Uniform( "tex", 0 );
		glDrawArrays( GL_TRIANGLES, 0, 6 );
	}

	{ // Mix with ambient light texture.
		r_OGLStateManager::UpdateState( g_light_pass_state );
		walls_ambient_light_pass_shader_.Bind();
		ambient_lightmap_texture_.Bind(0);
		walls_ambient_light_pass_shader_.Uniform( "tex", 0 );

		glBlendEquation( GL_MAX );
		walls_vertex_buffer_.Draw();
		glBlendEquation( GL_FUNC_ADD );
	}

	{ // Dynamic lights.
		r_OGLStateManager::UpdateState( g_light_pass_state );
		walls_light_pass_shader_.Bind();

		for( const MapState::RocketsContainer::value_type& rocket_value : map_state.GetRockets() )
		{
			MapData::Light light;
			if( gen_light_for_rocket( rocket_value.second, light ) )
				DrawWallsLight( light, nullptr, 0u, walls_vertices_.size() );
		}
		for( const MapState::LightFlash& light_flash : map_state.GetLightFlashes() )
		{
			MapData::Light light;
			gen_light_for_flash( light_flash, light );
			DrawWallsLight( light, nullptr, 0u, walls_vertices_.size() );
		}
		for( const MapState::LightSourcesContainer::value_type& light_source_value : map_state.GetLightSources() )
		{
			MapData::Light light;
			gen_light_for_source( light_source_value.second, light );
			DrawWallsLight( light, nullptr, 0u, walls_vertices_.size() );
		}
		for( const MapState::DirectedLightSourcesContainer::value_type& directed_light_source_value : map_state.GetDirectedLightSources() )
		{
			MapData::Light lights[ c_cone_light_circles ];
			gen_lights_for_directed_source( directed_light_source_value.second, lights );
			for( const MapData::Light& light : lights )
				DrawWallsLight( light, nullptr, 0u, walls_vertices_.size() );
		}
	}

	r_Framebuffer::BindScreenFramebuffer();
}

void MapLight::GetStaticWallLightmapCoord(
	const unsigned int static_wall_index,
	unsigned char* out_coord_xy ) const
{
	PC_ASSERT( static_wall_index < map_data_->static_walls.size() );

	if( !use_hd_dynamic_lightmap_ )
		return;

	std::memcpy(
		out_coord_xy,
		walls_vertices_[ static_walls_first_vertex_ + 2u * static_wall_index ].lightmap_coord_xy,
		2u );
}

void MapLight::GetDynamicWallLightmapCoord(
	const unsigned int dynamic_wall_index,
	unsigned char* out_coord_xy ) const
{
	PC_ASSERT( dynamic_wall_index < map_data_->dynamic_walls.size() );

	if( !use_hd_dynamic_lightmap_ )
		return;

	std::memcpy(
		out_coord_xy,
		walls_vertices_[ dynamic_walls_first_vertex_ + 4u * dynamic_wall_index ].lightmap_coord_xy,
		2u );
}

const r_Texture& MapLight::GetFullbrightLightmapDummy() const
{
	return fullbright_lightmap_dummy_;
}

const r_Texture& MapLight::GetFloorLightmap() const
{
	if( !use_hd_dynamic_lightmap_ )
		return static_lightmap_;

	return final_floor_lightmap_.GetTextures().front();
}

const r_Texture& MapLight::GetWallsLightmap() const
{
	if( !use_hd_dynamic_lightmap_ )
		return static_lightmap_;

	return final_walls_lightmap_.GetTextures().front();
}

void MapLight::PrepareMapWalls( const MapData& map_data )
{
	// Place walls in lightmap atlas.
	unsigned int x= 0u, y= 0u;

	static_walls_first_vertex_= 0u;
	walls_vertices_.resize( 2u * map_data.static_walls.size() );
	static_wall_reverse_first_vertex_.assign( map_data.static_walls.size(), ~0u );

	for( unsigned int w= 0u; w < map_data.static_walls.size(); w++ )
	{
		const MapData::Wall& in_wall= map_data.static_walls[w];
		WallVertex* const v= &walls_vertices_[ static_walls_first_vertex_ + w * 2u ];
		v[0].pos[0]= short( in_wall.vert_pos[0].x * 256.0f );
		v[0].pos[1]= short( in_wall.vert_pos[0].y * 256.0f );
		v[1].pos[0]= short( in_wall.vert_pos[1].x * 256.0f );
		v[1].pos[1]= short( in_wall.vert_pos[1].y * 256.0f );

		v[0].lightmap_coord_xy[0]= x;
		v[0].lightmap_coord_xy[1]= y;
		v[1].lightmap_coord_xy[0]= x + 1u;
		v[1].lightmap_coord_xy[1]= y;

		m_Vec2 normal( in_wall.vert_pos[0].y - in_wall.vert_pos[1].y, in_wall.vert_pos[1].x - in_wall.vert_pos[0].x );
		normal.Normalize();

		v[0].normal[0]= v[1].normal[0]= static_cast<char>( normal.x * g_normal_scale );
		v[0].normal[1]= v[1].normal[1]= static_cast<char>( normal.y * g_normal_scale );

		x++;
		if( x >= MapData::c_map_size )
		{
			x= 0u;
			y++;
		}
	}

	// Add segments with reverse normal for transparent walls
	for( unsigned int w= 0u; w < map_data.static_walls.size(); w++ )
	{
		const MapData::Wall& in_wall= map_data.static_walls[w];
		// TODO - check transparency criteria.
		if( !map_data.walls_textures[ in_wall.texture_id ].gso[1] )
			continue;

		walls_vertices_.resize( walls_vertices_.size() + 2u );
		static_wall_reverse_first_vertex_[w]= walls_vertices_.size() - 2u;
		WallVertex* const out_v= walls_vertices_.data() + walls_vertices_.size() - 2u;
		const WallVertex* const in_v= &walls_vertices_[ static_walls_first_vertex_ + w * 2u ];

		out_v[0]= in_v[0];
		out_v[1]= in_v[1];
		out_v[1].normal[0]= out_v[0].normal[0]= -in_v[0].normal[0];
		out_v[1].normal[1]= out_v[0].normal[1]= -in_v[0].normal[1];
	}

	dynamic_walls_first_vertex_= walls_vertices_.size();
	walls_vertices_.resize( dynamic_walls_first_vertex_ + 4u * map_data.dynamic_walls.size() );

	for( unsigned int w= 0u; w < map_data.dynamic_walls.size(); w++ )
	{
		const MapData::Wall& in_wall= map_data.dynamic_walls[w];
		WallVertex* const v= &walls_vertices_[ dynamic_walls_first_vertex_ + w * 4u ];
		v[0].pos[0]= short( in_wall.vert_pos[0].x * 256.0f );
		v[0].pos[1]= short( in_wall.vert_pos[0].y * 256.0f );
		v[1].pos[0]= short( in_wall.vert_pos[1].x * 256.0f );
		v[1].pos[1]= short( in_wall.vert_pos[1].y * 256.0f );

		v[0].lightmap_coord_xy[0]= x;
		v[0].lightmap_coord_xy[1]= y;
		v[1].lightmap_coord_xy[0]= x + 1u;
		v[1].lightmap_coord_xy[1]= y;

		m_Vec2 normal( in_wall.vert_pos[0].y - in_wall.vert_pos[1].y, in_wall.vert_pos[1].x - in_wall.vert_pos[0].x );
		normal.Normalize();

		v[0].normal[0]= v[1].normal[0]= static_cast<char>( normal.x * g_normal_scale );
		v[0].normal[1]= v[1].normal[1]= static_cast<char>( normal.y * g_normal_scale );

		// Segment with reverse normal. We need add light from both sides on dynamic walls.
		v[2]= v[0]; v[3]= v[1];
		v[2].normal[0]= -v[2].normal[0]; v[2].normal[1]= -v[2].normal[1];
		v[3].normal[0]= -v[3].normal[0]; v[3].normal[1]= -v[3].normal[1];

		x++;
		if( x >= MapData::c_map_size )
		{
			x= 0u;
			y++;
		}
	}

	// Send data to GPU.
	walls_vertex_buffer_.VertexData(
		walls_vertices_.data(),
		sizeof(WallVertex) * walls_vertices_.size(),
		sizeof(WallVertex) );

	walls_vertex_buffer_.SetPrimitiveType( GL_LINES );

	WallVertex v;
	walls_vertex_buffer_.VertexAttribPointer( 0, 2, GL_SHORT, false, ((char*)v.pos) - (char*)&v );
	walls_vertex_buffer_.VertexAttribPointer( 1, 2, GL_UNSIGNED_BYTE, false, ((char*)v.lightmap_coord_xy) - (char*)&v );
	walls_vertex_buffer_.VertexAttribPointer( 2, 2, GL_BYTE, true, ((char*)v.normal) - (char*)&v );
}

void MapLight::UpdateLightOnDynamicWalls( const MapState& map_state )
{
	const MapState::DynamicWalls& dynamic_walls= map_state.GetDynamicWalls();

	updated_dynamic_walls_flags_.clear();
	updated_dynamic_walls_flags_.resize( dynamic_walls.size(), false );

	unsigned int first_updated_wall= ~0u;
	unsigned int last_updated_wall= ~0u;

	for( unsigned int w= 0u; w < dynamic_walls.size(); w++ )
	{
		const MapState::DynamicWall& wall= dynamic_walls[w];
		WallVertex* const v= &walls_vertices_[ dynamic_walls_first_vertex_ + w * 4u ];

		short pos[2][2];
		for( unsigned int j= 0u; j < 2; j++ )
		{
			pos[j][0]= short( wall.vert_pos[j].x * 256.0f );
			pos[j][1]= short( wall.vert_pos[j].y * 256.0f );
		}

		if( std::memcmp( pos[0], v[0].pos, sizeof(short) * 2u ) != 0 || std::memcmp( pos[1], v[1].pos, sizeof(short) * 2u ) != 0 )
		{
			// Update flags
			updated_dynamic_walls_flags_[w]= true;
			if( first_updated_wall == ~0u )
				first_updated_wall= w;
			last_updated_wall= w;

			// Update position and normal.
			v[2].pos[0]= v[0].pos[0]= pos[0][0];
			v[2].pos[1]= v[0].pos[1]= pos[0][1];
			v[3].pos[0]= v[1].pos[0]= pos[1][0];
			v[3].pos[1]= v[1].pos[1]= pos[1][1];

			m_Vec2 normal( wall.vert_pos[0].y - wall.vert_pos[1].y, wall.vert_pos[1].x - wall.vert_pos[0].x );
			normal.Normalize();

			v[1].normal[0]= v[0].normal[0]= static_cast<char>( normal.x * g_normal_scale );
			v[1].normal[1]= v[0].normal[1]= static_cast<char>( normal.y * g_normal_scale );
			v[3].normal[0]= v[2].normal[0]= -v[0].normal[0];
			v[3].normal[1]= v[2].normal[1]= -v[0].normal[1];
		}
	}

	if( first_updated_wall == ~0u || last_updated_wall == ~0u )
		return; // Nothing to update.

	// Update GPU data.
	walls_vertex_buffer_.VertexSubData(
		walls_vertices_.data() + dynamic_walls_first_vertex_ + first_updated_wall * 4u,
		( 1u + last_updated_wall - first_updated_wall ) * 4u * sizeof(WallVertex),
		( dynamic_walls_first_vertex_ + first_updated_wall * 4u ) * sizeof(WallVertex) );

	// Clear shadowmap.
	shadowmap_.Bind();
	r_OGLStateManager::UpdateState( g_lightmap_clear_state );
	glClear( GL_COLOR_BUFFER_BIT );

	// Recalculate light for dynamic walls.
	base_walls_lightmap_.Bind();
	walls_light_pass_shader_.Bind();
	walls_vertex_buffer_.Bind();

	// Dynamic lights and cleared shadowmap are used here, full shadowmap sampling.
	walls_light_pass_shader_.Uniform( "shadowmap_uv_scale", g_identity_shadow_uv_scale );
	walls_light_pass_shader_.Uniform( "shadowmap_uv_offset", g_identity_shadow_uv_offset );

	const std::vector<bool>& static_lights_extinguished= map_state.GetStaticLightsExtinguished();

	for( unsigned int w= first_updated_wall; w <= last_updated_wall; w++ )
	{
		if( !updated_dynamic_walls_flags_[w] ) continue;
		const MapState::DynamicWall& wall= dynamic_walls[w];

		// Clear individual wall lightmap with "black" light.
		r_OGLStateManager::UpdateState( g_lightmap_clear_state );

		shadowmap_.GetTextures().front().Bind(0);

		walls_light_pass_shader_.Uniform( "shadowmap", int(0) );
		walls_light_pass_shader_.Uniform( "light_pos", m_Vec2( 0.0f, 0.0f ));
		walls_light_pass_shader_.Uniform( "light_power", 0.0f );
		walls_light_pass_shader_.Uniform( "max_light_level", 0.0f );
		walls_light_pass_shader_.Uniform( "min_radius", 0.5f );
		walls_light_pass_shader_.Uniform( "max_radius", 1.0f );

		glDrawArrays( GL_LINES, dynamic_walls_first_vertex_ + w * 4u, 4u );

		// Add light from nearest sources.
		r_OGLStateManager::UpdateState( g_light_pass_state );
		for( unsigned int light_index= 0u; light_index < map_data_->lights.size(); light_index++ )
		{
			const MapData::Light& light= map_data_->lights[ light_index ];

			// Do not add extinguished lights back.
			if( light_index < static_lights_extinguished.size() &&
				static_lights_extinguished[ light_index ] )
				continue;

			if( DistanceToLineSegment( light.pos, wall.vert_pos[0], wall.vert_pos[1] ) > light.outer_radius )
				continue;

			walls_light_pass_shader_.Uniform( "shadowmap", int(0) );
			walls_light_pass_shader_.Uniform( "light_pos", light.pos );
			walls_light_pass_shader_.Uniform( "light_power", light.power * g_walls_light_scale );
			walls_light_pass_shader_.Uniform( "max_light_level", light.max_light_level * g_walls_light_scale );
			walls_light_pass_shader_.Uniform( "min_radius", light.inner_radius );
			walls_light_pass_shader_.Uniform( "max_radius", light.outer_radius );

			glDrawArrays( GL_LINES, dynamic_walls_first_vertex_ + w * 4u, 4u );
		}
	}

	r_Framebuffer::BindScreenFramebuffer();
}

void MapLight::PrepareLightIslands( const MapData& map_data )
{
	// Clear, because resize does not reset already existing elements (map may be changed).
	light_islands_.clear();
	light_islands_.resize( map_data.lights.size() );
	light_shadow_caches_.clear();
	light_shadow_caches_.resize( map_data.lights.size() );

	const unsigned int shadowmap_size= shadowmap_.Width();
	const float shadowmap_scale= float( shadowmap_size ) / float( MapData::c_map_size );

	for( unsigned int i= 0u; i < map_data.lights.size(); i++ )
	{
		const MapData::Light& light= map_data.lights[i];

		if( light.power <= 1.0f )
			continue; // This light is not added to base lightmaps, island is not needed.

		LightIsland& island= light_islands_[i];

		// Island is scissored shadowmap region, which covers whole light influence.
		// Same region is used for floor lightmap erase and re-draw.
		const int center_x= int( light.pos.x * shadowmap_scale );
		const int center_y= int( light.pos.y * shadowmap_scale );
		const int radius= int( light.outer_radius * shadowmap_scale ) + 4;

		island.texel_x0= std::max( 0, center_x - radius );
		island.texel_y0= std::max( 0, center_y - radius );
		island.texel_x1= std::min( int( shadowmap_size ), center_x + radius );
		island.texel_y1= std::min( int( shadowmap_size ), center_y + radius );

		// Light is totally outside of the map, it does not affect lightmaps.
		if( island.texel_x1 <= island.texel_x0 || island.texel_y1 <= island.texel_y0 )
			continue;

		island.baked= true;

		const float inv_width= 1.0f / float( island.texel_x1 - island.texel_x0 );
		const float inv_height= 1.0f / float( island.texel_y1 - island.texel_y0 );

		island.shadow_uv_scale= m_Vec2( shadowmap_scale * inv_width, shadowmap_scale * inv_height );
		island.shadow_uv_offset= m_Vec2( -float( island.texel_x0 ) * inv_width, -float( island.texel_y0 ) * inv_height );
	}

	// Build floor overlap lists. Floor lightmap quad of light (extended by lightmap texel,
	// as in DrawFloorLight) intersects island of another light - this light affects pixels
	// of island and must be re-drawn there after extinguishing.
	const float lightmap_texel_size= float( MapData::c_map_size ) / float( shadowmap_size );

	for( unsigned int i= 0u; i < map_data.lights.size(); i++ )
	{
		LightIsland& island= light_islands_[i];

		if( !island.baked )
			continue;

		for( unsigned int j= 0u; j < map_data.lights.size(); j++ )
		{
			if( j == i || !light_islands_[j].baked )
				continue;

			const MapData::Light& other_light= map_data.lights[j];
			const float quad_half_size= other_light.outer_radius + lightmap_texel_size;

			// Quad bounds in texels, rounded outward.
			const int quad_x0= int( std::floor( ( other_light.pos.x - quad_half_size ) * shadowmap_scale ) );
			const int quad_y0= int( std::floor( ( other_light.pos.y - quad_half_size ) * shadowmap_scale ) );
			const int quad_x1= int( std::ceil( ( other_light.pos.x + quad_half_size ) * shadowmap_scale ) );
			const int quad_y1= int( std::ceil( ( other_light.pos.y + quad_half_size ) * shadowmap_scale ) );

			const bool overlaps=
				quad_x0 < island.texel_x1 && island.texel_x0 < quad_x1 &&
				quad_y0 < island.texel_y1 && island.texel_y0 < quad_y1;

			if( overlaps )
				island.floor_overlap_lights.push_back( j );
		}
	}
}

void MapLight::PrepareWallLights( const MapData& map_data )
{
	const unsigned int static_walls_count= map_data.static_walls.size();

	wall_lights_.assign( static_walls_count + map_data.dynamic_walls.size(), std::vector<unsigned int>() );

	for( unsigned int w= 0u; w < static_walls_count; w++ )
	{
		const MapData::Wall& wall= map_data.static_walls[w];
		CollectWallLights( map_data, wall.vert_pos[0], wall.vert_pos[1], wall_lights_[w] );
	}

	// Note: dynamic walls are moved, so this list is only initial state. ExtinguishLight
	// re-collects lights for dynamic walls from current positions.
	for( unsigned int w= 0u; w < map_data.dynamic_walls.size(); w++ )
	{
		const MapData::Wall& wall= map_data.dynamic_walls[w];
		CollectWallLights( map_data, wall.vert_pos[0], wall.vert_pos[1], wall_lights_[ static_walls_count + w ] );
	}
}

bool MapLight::IsLightExtinguished(
	const unsigned int light_index,
	const std::vector<bool>& static_lights_extinguished ) const
{
	return light_index < static_lights_extinguished.size() &&
		static_lights_extinguished[ light_index ];
}

void MapLight::ExtinguishLight(
	const unsigned int light_index,
	const MapState& map_state )
{
	if( !use_hd_dynamic_lightmap_ )
		return;

	if( light_index >= light_islands_.size() )
		return;

	const LightIsland& island= light_islands_[ light_index ];

	if( !island.baked )
		return; // This light is not added to base lightmaps.

	const std::vector<bool>& static_lights_extinguished= map_state.GetStaticLightsExtinguished();

	const unsigned int static_walls_count= map_data_->static_walls.size();

	// Walls lightmap.
	base_walls_lightmap_.Bind();
	walls_light_pass_shader_.Bind();

	glEnable( GL_SCISSOR_TEST );

	for( unsigned int w= 0u; w < static_walls_count; w++ )
	{
		const std::vector<unsigned int>& wall_light_list= wall_lights_[w];

		bool affected= false;
		for( const unsigned int list_light_index : wall_light_list )
		{
			if( list_light_index == light_index )
			{
				affected= true;
				break;
			}
		}

		if( !affected )
			continue;

		const WallVertex* const cell_vertex= &walls_vertices_[ static_walls_first_vertex_ + w * 2u ];
		const int cell_x= int( cell_vertex->lightmap_coord_xy[0] ) * g_wall_lightmap_size;
		const int cell_y= int( cell_vertex->lightmap_coord_xy[1] );

		glScissor( cell_x, cell_y, g_wall_lightmap_size, 1 );

		// Erase wall cell.
		r_OGLStateManager::UpdateState( g_lightmap_clear_state );
		glClear( GL_COLOR_BUFFER_BIT );

		// Re-draw all lights, which affect this wall.
		r_OGLStateManager::UpdateState( g_light_pass_state );

		const unsigned int vertex_begin= static_walls_first_vertex_ + w * 2u;
		const unsigned int reverse_vertex_begin= static_wall_reverse_first_vertex_[w];

		for( const unsigned int other_index : wall_light_list )
		{
			if( IsLightExtinguished( other_index, static_lights_extinguished ) )
				continue;

			DrawWallsLight(
				map_data_->lights[ other_index ], &light_islands_[ other_index ], vertex_begin, 2u );

			// Transparent walls have reverse normal segment in the same cell.
			if( reverse_vertex_begin != ~0u )
				DrawWallsLight(
					map_data_->lights[ other_index ], &light_islands_[ other_index ], reverse_vertex_begin, 2u );
		}
	}

	// Dynamic walls are moved, so re-collect lights from current positions.
	const MapState::DynamicWalls& dynamic_walls= map_state.GetDynamicWalls();

	const m_Vec2 extinguished_light_pos= map_data_->lights[ light_index ].pos;
	const float extinguished_light_radius= map_data_->lights[ light_index ].outer_radius;

	for( unsigned int w= 0u; w < dynamic_walls.size(); w++ )
	{
		const MapState::DynamicWall& wall= dynamic_walls[w];

		if( DistanceToLineSegment( extinguished_light_pos, wall.vert_pos[0], wall.vert_pos[1] ) > extinguished_light_radius )
			continue; // Wall is not affected by extinguished light.

		const WallVertex* const cell_vertex= &walls_vertices_[ dynamic_walls_first_vertex_ + w * 4u ];
		const int cell_x= int( cell_vertex->lightmap_coord_xy[0] ) * g_wall_lightmap_size;
		const int cell_y= int( cell_vertex->lightmap_coord_xy[1] );

		glScissor( cell_x, cell_y, g_wall_lightmap_size, 1 );

		// Erase wall cell.
		r_OGLStateManager::UpdateState( g_lightmap_clear_state );
		glClear( GL_COLOR_BUFFER_BIT );

		// Re-draw all lights, which affect this wall.
		r_OGLStateManager::UpdateState( g_light_pass_state );

		const unsigned int vertex_begin= dynamic_walls_first_vertex_ + w * 4u;

		for( unsigned int other_index= 0u; other_index < map_data_->lights.size(); other_index++ )
		{
			const MapData::Light& light= map_data_->lights[ other_index ];

			if( light.power <= 1.0f || IsLightExtinguished( other_index, static_lights_extinguished ) )
				continue;
			if( DistanceToLineSegment( light.pos, wall.vert_pos[0], wall.vert_pos[1] ) > light.outer_radius )
				continue;

			DrawWallsLight( light, &light_islands_[ other_index ], vertex_begin, 4u );
		}
	}

	glDisable( GL_SCISSOR_TEST );

	// Floor lightmap.
	base_floor_lightmap_.Bind();
	floor_light_pass_shader_.Bind();

	glEnable( GL_SCISSOR_TEST );
	glScissor(
		island.texel_x0, island.texel_y0,
		island.texel_x1 - island.texel_x0, island.texel_y1 - island.texel_y0 );

	// Erase island.
	r_OGLStateManager::UpdateState( g_lightmap_clear_state );
	glClear( GL_COLOR_BUFFER_BIT );

	// Re-draw lights, which overlap island.
	r_OGLStateManager::UpdateState( g_light_pass_state );

	for( const unsigned int other_index : island.floor_overlap_lights )
	{
		if( IsLightExtinguished( other_index, static_lights_extinguished ) )
			continue;

		DrawFloorLight( map_data_->lights[ other_index ], &light_islands_[ other_index ] );
	}

	glDisable( GL_SCISSOR_TEST );

	r_Framebuffer::BindScreenFramebuffer();
}

void MapLight::DrawFloorLight( const MapData::Light& light, const LightIsland* island )
{
	if( island != nullptr )
		island->shadow_texture->Bind( 0 );
	else
		shadowmap_.GetTextures().front().Bind( 0 );

	const float lightmap_texel_size= float( MapData::c_map_size ) / float( base_floor_lightmap_.Width() );
	const float half_map_size= 0.5f * float(MapData::c_map_size);
	const float extended_radius= light.outer_radius + lightmap_texel_size;

	m_Mat4 world_scale_mat, viewport_scale_mat, world_shift_mat, viewport_shift_mat, world_mat, viewport_mat;
	world_scale_mat.Scale( extended_radius );
	viewport_scale_mat.Scale( extended_radius / half_map_size );

	world_shift_mat.Translate( m_Vec3( light.pos, 0.0f ) );
	viewport_shift_mat.Translate(
		m_Vec3(
			( light.pos - m_Vec2( half_map_size, half_map_size ) ) / half_map_size,
			0.0f ) );

	world_mat= world_scale_mat * world_shift_mat;
	viewport_mat= viewport_scale_mat * viewport_shift_mat;

	floor_light_pass_shader_.Uniform( "shadowmap", int(0) );

	if( island != nullptr )
	{
		floor_light_pass_shader_.Uniform( "shadowmap_uv_scale", island->shadow_uv_scale );
		floor_light_pass_shader_.Uniform( "shadowmap_uv_offset", island->shadow_uv_offset );
	}
	else
	{
		floor_light_pass_shader_.Uniform( "shadowmap_uv_scale", g_identity_shadow_uv_scale );
		floor_light_pass_shader_.Uniform( "shadowmap_uv_offset", g_identity_shadow_uv_offset );
	}

	floor_light_pass_shader_.Uniform( "view_matrix", viewport_mat );
	floor_light_pass_shader_.Uniform( "world_matrix", world_mat );
	floor_light_pass_shader_.Uniform( "light_pos", light.pos );
	floor_light_pass_shader_.Uniform( "light_power", light.power * g_floor_light_scale );
	floor_light_pass_shader_.Uniform( "max_light_level", light.max_light_level * g_floor_light_scale );
	floor_light_pass_shader_.Uniform( "min_radius", light.inner_radius );
	floor_light_pass_shader_.Uniform( "max_radius", light.outer_radius );

	glDrawArrays( GL_TRIANGLES, 0, 6 );
}

void MapLight::DrawWallsLight(
	const MapData::Light& light,
	const LightIsland* island,
	const unsigned int vertex_begin, const unsigned int vertex_count )
{
	walls_vertex_buffer_.Bind();

	if( island != nullptr )
		island->shadow_texture->Bind( 0 );
	else
		shadowmap_.GetTextures().front().Bind( 0 );

	walls_light_pass_shader_.Uniform( "shadowmap", int(0) );

	if( island != nullptr )
	{
		walls_light_pass_shader_.Uniform( "shadowmap_uv_scale", island->shadow_uv_scale );
		walls_light_pass_shader_.Uniform( "shadowmap_uv_offset", island->shadow_uv_offset );
	}
	else
	{
		walls_light_pass_shader_.Uniform( "shadowmap_uv_scale", g_identity_shadow_uv_scale );
		walls_light_pass_shader_.Uniform( "shadowmap_uv_offset", g_identity_shadow_uv_offset );
	}

	walls_light_pass_shader_.Uniform( "light_pos", light.pos );
	walls_light_pass_shader_.Uniform( "light_power", light.power * g_walls_light_scale );
	walls_light_pass_shader_.Uniform( "max_light_level", light.max_light_level * g_walls_light_scale );
	walls_light_pass_shader_.Uniform( "min_radius", light.inner_radius );
	walls_light_pass_shader_.Uniform( "max_radius", light.outer_radius );

	glDrawArrays( GL_LINES, vertex_begin, vertex_count );
}

} // namespace PanzerChasm
