/*
   Copyright (C) 2001-2006, William Joseph.
   All Rights Reserved.

   This file is part of GtkRadiant.

   GtkRadiant is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2 of the License, or
   (at your option) any later version.

   GtkRadiant is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with GtkRadiant; if not, write to the Free Software
   Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "renderstate.h"

#include "debugging/debugging.h"

#include "ishaders.h"
#include "irender.h"
#include "itextures.h"
#include "igl.h"
#include "iglrender.h"
#include "renderable.h"
#include "qerplugin.h"

#include <set>
#include <cstdlib>
#include <vector>
#include <list>
#include <map>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>

#include "math/matrix.h"
#include "math/aabb.h"
#include "math/pi.h"
#include "math/frustum.h"
#include "generic/callback.h"
#include "texturelib.h"
#include "string/string.h"
#include "container/hashfunc.h"
#include "container/cache.h"
#include "generic/reference.h"
#include "moduleobservers.h"
#include "stream/filestream.h"
#include "stream/stringstream.h"
#include "os/file.h"
#include "preferences.h"

#include "xywindow.h"
#include "camwindow.h"
#include "fogvolumes.h"
#include "skyenvironment.h"
#include "cascade.h"
#include "renderer.h"
#include "view.h"
#include "iscenegraph.h"



#define DEBUG_RENDER 0

inline void debug_string( const char* string ){
#if ( DEBUG_RENDER )
	globalOutputStream() << string << '\n';
#endif
}

inline void debug_int( const char* comment, int i ){
#if ( DEBUG_RENDER )
	globalOutputStream() << comment << ' ' << i << '\n';
#endif
}

inline void debug_colour( const char* comment ){
#if ( DEBUG_RENDER )
	Vector4 v;
	gl().glGetFloatv( GL_CURRENT_COLOR, reinterpret_cast<float*>( &v ) );
	globalOutputStream() << comment << " colour: "
	                     << v[0] << ' '
	                     << v[1] << ' '
	                     << v[2] << ' '
	                     << v[3];
	if ( gl().glIsEnabled( GL_COLOR_ARRAY ) ) {
		globalOutputStream() << " ARRAY";
	}
	if ( gl().glIsEnabled( GL_COLOR_MATERIAL ) ) {
		globalOutputStream() << " MATERIAL";
	}
	globalOutputStream() << '\n';
#endif
}

#include "timer.h"

StringOutputStream g_renderer_stats;
std::size_t g_count_prims;
std::size_t g_count_states;
std::size_t g_count_transforms;
/// lighting-mode counters (lighting-preview-perf): light-pass draws and light parameter uploads, reset with the others
std::size_t g_count_lightDraws;
std::size_t g_count_lightUploads;
/// shadow regions rendered: 3 per sun refit, 1 per spot or area tile. The shadow update runs before Renderer_ResetStats,
/// so ShaderCache_updateShadows and ShaderCache_releaseShadows zero it instead.
std::size_t g_count_shadowRegions;
/// set by OpenGLShaderCache::render when it draws in PBR lighting mode, so only that frame's stats line gets the lighting fields
bool g_stats_pbrLighting;
Timer g_timer;

inline void count_prim(){
	++g_count_prims;
}

inline void count_state(){
	++g_count_states;
}

inline void count_transform(){
	++g_count_transforms;
}

void Renderer_ResetStats(){
	g_count_prims = 0;
	g_count_states = 0;
	g_count_transforms = 0;
	g_count_lightDraws = 0;
	g_count_lightUploads = 0;
	g_stats_pbrLighting = false; // the XY views share this line; only a PBR lighting frame sets it again
	g_timer.start();
}

const char* Renderer_GetStats( int frame2frame ){
	g_renderer_stats.clear();
	g_renderer_stats << "prims: " << g_count_prims
					 << " | states: " << g_count_states
					 << " | transforms: " << g_count_transforms
					 << " | msec: " << g_timer.elapsed_msec()
					 << " | f2f: " << frame2frame;
	if ( g_stats_pbrLighting ) {
		g_renderer_stats << " | lights: " << g_count_lightDraws
						 << " | uploads: " << g_count_lightUploads
						 << " | shadow: " << g_count_shadowRegions;
	}
	return g_renderer_stats.c_str();
}

void Renderer_GetCounts( RendererCounts& counts ) {
	counts.prims = g_count_prims;
	counts.lightDraws = g_count_lightDraws;
	counts.lightUploads = g_count_lightUploads;
	counts.shadowRegions = g_count_shadowRegions;
	counts.pbrLighting = g_stats_pbrLighting;
}


void printShaderLog( GLuint shader ){
	GLint log_length = 0;
	gl().glGetShaderiv( shader, GL_INFO_LOG_LENGTH, &log_length );

	Array<char> log( log_length );
	gl().glGetShaderInfoLog( shader, log_length, &log_length, log.data() );

	globalErrorStream() << StringRange( log.begin(), log_length ) << '\n';
}

void printProgramLog( GLuint program ){
	GLint log_length = 0;
	gl().glGetProgramiv( program, GL_INFO_LOG_LENGTH, &log_length );

	Array<char> log( log_length );
	gl().glGetProgramInfoLog( program, log_length, &log_length, log.data() );

	globalErrorStream() << StringRange( log.begin(), log_length ) << '\n';
}

void createShader( GLuint program, const char* filename, GLenum type, const char* prefix = nullptr ) {
	GLuint shader = gl().glCreateShader( type );
	GlobalOpenGL_debugAssertNoErrors();

	// load shader
	{
		std::size_t size = file_size( filename );
		FileInputStream file( filename );
		ASSERT_MESSAGE( !file.failed(), "failed to open " << Quoted( filename ) );
		Array<GLchar> buffer( size );
		size = file.read( reinterpret_cast<StreamBase::byte_type*>( buffer.data() ), size );

		// an optional prefix (#define lines) goes before the file, which then must not start with #version
		const GLchar* strings[2] = { prefix != nullptr ? prefix : "", buffer.data() };
		GLint lengths[2] = { prefix != nullptr ? GLint( strlen( prefix ) ) : 0, GLint( size ) };
		gl().glShaderSource( shader, 2, strings, lengths );
	}

	// compile shader
	{
		gl().glCompileShader( shader );

		GLint compiled = 0;
		gl().glGetShaderiv( shader, GL_COMPILE_STATUS, &compiled );

		if ( !compiled ) {
			printShaderLog( shader );
		}

		ASSERT_MESSAGE( compiled, "shader compile failed: " << Quoted( filename ) );
	}

	// attach shader
	gl().glAttachShader( program, shader );

	gl().glDeleteShader( shader );

	GlobalOpenGL_debugAssertNoErrors();
}

void GLSLProgram_link( GLuint program ){
	gl().glLinkProgram( program );

	GLint linked = false;
	gl().glGetProgramiv( program, GL_LINK_STATUS, &linked );

	if ( !linked ) {
		printProgramLog( program );
	}

	ASSERT_MESSAGE( linked, "program link failed" );
}

void GLSLProgram_validate( GLuint program ){
	gl().glValidateProgram( program );

	GLint validated = false;
	gl().glGetProgramiv( program, GL_VALIDATE_STATUS, &validated );

	if ( !validated ) {
		printProgramLog( program );
	}

	ASSERT_MESSAGE( validated, "program validation failed" );
}

bool g_bumpGLSLPass_enabled = false;
bool g_depthfillPass_enabled = false;

class GLSLBumpProgram : public GLProgram
{
public:
	GLuint m_program;
	qtexture_t* m_light_attenuation_xy;
	qtexture_t* m_light_attenuation_z;
	GLint u_view_origin;
	GLint u_light_origin;
	GLint u_light_color;
	GLint u_bump_scale;
	GLint u_specular_exponent;

	GLSLBumpProgram() : m_program( 0 ), m_light_attenuation_xy( 0 ), m_light_attenuation_z( 0 ){
	}

	void create(){
		// create program
		m_program = gl().glCreateProgram();

		// create shader
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/lighting_DBS_omni_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/lighting_DBS_omni_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );
		GLSLProgram_validate( m_program );

		gl().glUseProgram( m_program );

		gl().glBindAttribLocation( m_program, c_attr_TexCoord0, "attr_TexCoord0" );
		gl().glBindAttribLocation( m_program, c_attr_Tangent, "attr_Tangent" );
		gl().glBindAttribLocation( m_program, c_attr_Binormal, "attr_Binormal" );

		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_diffusemap" ), 0 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_bumpmap" ), 1 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_specularmap" ), 2 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_attenuationmap_xy" ), 3 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_attenuationmap_z" ), 4 );

		u_view_origin = gl().glGetUniformLocation( m_program, "u_view_origin" );
		u_light_origin = gl().glGetUniformLocation( m_program, "u_light_origin" );
		u_light_color = gl().glGetUniformLocation( m_program, "u_light_color" );
		u_bump_scale = gl().glGetUniformLocation( m_program, "u_bump_scale" );
		u_specular_exponent = gl().glGetUniformLocation( m_program, "u_specular_exponent" );

		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}

	void enable() override {
		gl().glUseProgram( m_program );

		gl().glEnableVertexAttribArray( c_attr_TexCoord0 );
		gl().glEnableVertexAttribArray( c_attr_Tangent );
		gl().glEnableVertexAttribArray( c_attr_Binormal );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "enable bump" );
		g_bumpGLSLPass_enabled = true;
	}

	void disable() override {
		gl().glUseProgram( 0 );

		gl().glDisableVertexAttribArray( c_attr_TexCoord0 );
		gl().glDisableVertexAttribArray( c_attr_Tangent );
		gl().glDisableVertexAttribArray( c_attr_Binormal );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "disable bump" );
		g_bumpGLSLPass_enabled = false;
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
		Matrix4 world2local( localToWorld );
		matrix4_affine_invert( world2local );

		Vector3 localLight( origin );
		matrix4_transform_point( world2local, localLight );

		Vector3 localViewer( viewer );
		matrix4_transform_point( world2local, localViewer );

		Matrix4 local2light( world2light );
		matrix4_multiply_by_matrix4( local2light, localToWorld ); // local->world->light

		gl().glUniform3f( u_view_origin, localViewer.x(), localViewer.y(), localViewer.z() );
		gl().glUniform3f( u_light_origin, localLight.x(), localLight.y(), localLight.z() );
		gl().glUniform3f( u_light_color, colour.x(), colour.y(), colour.z() );
		gl().glUniform1f( u_bump_scale, 1.f );
		gl().glUniform1f( u_specular_exponent, 32.f );

		gl().glActiveTexture( GL_TEXTURE3 );
		gl().glClientActiveTexture( GL_TEXTURE3 );

		gl().glMatrixMode( GL_TEXTURE );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &local2light ) );
		gl().glMatrixMode( GL_MODELVIEW );

		GlobalOpenGL_debugAssertNoErrors();
	}
};

GLSLBumpProgram g_bumpGLSL;


class GLSLDepthFillProgram : public GLProgram
{
public:
	GLuint m_program;

	void create(){
		// create program
		m_program = gl().glCreateProgram();

		// create shader
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/zfill_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/zfill_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );
		GLSLProgram_validate( m_program );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}
	void enable() override {
		gl().glUseProgram( m_program );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "enable depthfill" );
		g_depthfillPass_enabled = true;
	}
	void disable() override {
		gl().glUseProgram( 0 );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "disable depthfill" );
		g_depthfillPass_enabled = false;
	}
	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
};

GLSLDepthFillProgram g_depthFillGLSL;


class GLSLSkyboxProgram : public GLProgram
{
public:
	GLuint m_program;
	GLint u_view_origin;

	GLSLSkyboxProgram() : m_program( 0 ){
	}

	void create(){
		// create program
		m_program = gl().glCreateProgram();

		// create shader
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/skybox_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/skybox_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );
		GLSLProgram_validate( m_program );

		gl().glUseProgram( m_program );

		u_view_origin = gl().glGetUniformLocation( m_program, "u_view_origin" );

		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}

	void enable() override {
		gl().glUseProgram( m_program );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "enable skybox" );
	}

	void disable() override {
		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "disable skybox" );
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
		gl().glUniform3f( u_view_origin, viewer.x(), viewer.y(), viewer.z() );

		GlobalOpenGL_debugAssertNoErrors();
	}
};

GLSLSkyboxProgram g_skyboxGLSL;


/// \brief Whether lighting mode draws into the camera's HDR target this frame (false: the fallback draws to the window).
bool g_hdrTargetBound = false;

void ShaderCache_setHDRTargetBound( bool bound ) {
	g_hdrTargetBound = bound;
}

/// \brief Lighting-mode sky (fog-preview design decision 3), sky_lit_vp/sky_lit_fp: variant 0 samples a cloud layer's sky stage
/// image, variant 1 a farbox cubemap. Unlit; writes the inverse tonemap to attachment 0 and its depth to the sky attachment.
class GLSLSkyLitProgram
{
public:
	struct Variant
	{
		GLuint program = 0;
		GLint u_view_origin = -1;
		GLint u_colour = -1;
		GLint u_exposure = -1;
		GLint u_hdr = -1;
	};
	Variant m_variants[2];

	void create() {
		for ( int farbox = 0; farbox < 2; ++farbox ) {
			Variant& v = m_variants[farbox];
			v.program = gl().glCreateProgram();
			{
				StringOutputStream filename( 256 );
				const char* prefix = farbox ? "#define FARBOX\n" : "";
				createShader( v.program, filename( GlobalRadiant().getAppPath(), "gl/sky_lit_vp.glsl" ), GL_VERTEX_SHADER, prefix );
				createShader( v.program, filename( GlobalRadiant().getAppPath(), "gl/sky_lit_fp.glsl" ), GL_FRAGMENT_SHADER, prefix );
			}
			GLSLProgram_link( v.program );
			GLSLProgram_validate( v.program );
			gl().glUseProgram( v.program );
			gl().glUniform1i( gl().glGetUniformLocation( v.program, "u_image" ), 0 );
			v.u_view_origin = gl().glGetUniformLocation( v.program, "u_view_origin" );
			v.u_colour = gl().glGetUniformLocation( v.program, "u_colour" );
			v.u_exposure = gl().glGetUniformLocation( v.program, "u_exposure" );
			v.u_hdr = gl().glGetUniformLocation( v.program, "u_hdr" );
			gl().glUseProgram( 0 );
		}
		GlobalOpenGL_debugAssertNoErrors();
	}
	void destroy() {
		for ( Variant& v : m_variants ) {
			gl().glDeleteProgram( v.program );
			v = Variant();
		}
	}
	bool created() const {
		return m_variants[0].program != 0;
	}
};

GLSLSkyLitProgram g_skyLitGLSL;

/// \brief One sky shader's use of g_skyLitGLSL: its variant and rgbGen const. While the HDR target is bound it draws to both
/// attachments, and returns to attachment 0 alone when disabled.
class GLSLSkyLitMaterialProgram final : public GLProgram
{
	const bool m_farbox;
	const Vector3 m_colour;
	bool m_drawBuffers = false;
public:
	GLSLSkyLitMaterialProgram( bool farbox, const Vector3& colour ) : m_farbox( farbox ), m_colour( colour ) {
	}
	void enable() override {
		const GLSLSkyLitProgram::Variant& v = g_skyLitGLSL.m_variants[m_farbox ? 1 : 0];
		gl().glUseProgram( v.program );
		gl().glUniform3f( v.u_colour, m_colour[0], m_colour[1], m_colour[2] );
		gl().glUniform1f( v.u_exposure, Camera_lightingExposure() );
		gl().glUniform1f( v.u_hdr, g_hdrTargetBound ? 1.f : 0.f );
		m_drawBuffers = g_hdrTargetBound;
		if ( m_drawBuffers ) {
			const GLenum buffers[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
			gl().glDrawBuffers( 2, buffers );
		}
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "enable sky_lit" );
	}
	void disable() override {
		if ( m_drawBuffers ) {
			gl().glDrawBuffer( GL_COLOR_ATTACHMENT0 );
			m_drawBuffers = false;
		}
		gl().glUseProgram( 0 );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "disable sky_lit" );
	}
	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
		const GLSLSkyLitProgram::Variant& v = g_skyLitGLSL.m_variants[m_farbox ? 1 : 0];
		gl().glUniform3f( v.u_view_origin, viewer.x(), viewer.y(), viewer.z() );
	}
};


// The PBR lighting preview: a per-game camera preference ("PBR lighting preview") of type="q3" games.
// ShaderCache_pbrGame() answers "is the preview active".
bool g_pbrPreview = true; // the preference value; only consulted for type="q3" games

inline GLenum IShader_alphaFuncGL( IShader::EAlphaFunc func ){
	switch ( func )
	{
	case IShader::eEqual: return GL_EQUAL;
	case IShader::eLess: return GL_LESS;
	case IShader::eGreater: return GL_GREATER;
	case IShader::eLEqual: return GL_LEQUAL;
	case IShader::eGEqual: return GL_GEQUAL;
	default: return GL_ALWAYS;
	}
}

bool ShaderCache_pbrPreviewOffered(){
	return g_pGameDescription->mGameType == "q3";
}

bool ShaderCache_pbrGame(){
	return g_pbrPreview && ShaderCache_pbrPreviewOffered();
}

bool ShaderCache_getPBRPreview(){
	return g_pbrPreview;
}

class OpenGLShaderCache;
static OpenGLShaderCache* g_ShaderCache;
void ShaderCache_setPBRPreview_impl( bool enabled );

void ShaderCache_setPBRPreview( bool enabled ){
	if ( g_ShaderCache == 0 ) { // preferences are imported before the cache exists
		g_pbrPreview = enabled;
	}
	else if ( g_pbrPreview != enabled ) {
		ShaderCache_setPBRPreview_impl( enabled );
	}
}

// ============================================================================
// Shadow maps. Generation lives further down, next to the light registry it needs; only the per-frame
// assignment table is declared here, because the lighting program reads it in setLightParams.
// ============================================================================

/// Edge of either atlas, in texels.
const std::size_t c_shadowAtlasSize = 2048;
/// Edge of one spot light's region of the spot atlas, in texels.
const std::size_t c_spotShadowTileSize = 512;
const std::size_t c_spotShadowTilesPerRow = c_shadowAtlasSize / c_spotShadowTileSize;
/// How many spot and area lights the atlas holds at once.
const std::size_t c_spotShadowTileCount = c_spotShadowTilesPerRow * c_spotShadowTilesPerRow;
/// Near plane of a spot light's shadow frustum, in map units.
const float c_spotShadowNear = 4.f;
/// Five material textures plus the two atlases. The LTC tables take unit 7 (c_ltcTextureUnit).
const GLint c_shadowTextureUnits = 7;

/// \brief What the lighting program needs in order to sample one light's shadow, for the duration of a frame.
/// The entity only reports whether the light casts (RendererLightParams::castsShadows); everything here is the
/// renderer's, because it is the renderer that owns the atlases.
struct ShadowAssignment
{
	bool sun;                                        ///< false for a spot light, which uses index 0 only
	std::size_t cascades;                            ///< 1 for a spot, c_shadowCascadeCount for the sun
	Matrix4 worldToShadow[c_shadowCascadeCount];     ///< world space -> light clip space
	Vector4 uvScaleOffset[c_shadowCascadeCount];     ///< xy scale, zw offset of the atlas region
	float splits[c_shadowCascadeCount];              ///< sun only: view space distance at which each cascade ends
};

typedef std::map<const RendererLight*, ShadowAssignment> ShadowAssignments;
ShadowAssignments g_shadowAssignments;
/// The camera view matrix the cascades were fitted to; cascade selection needs view space depth.
Matrix4 g_shadowCameraView( g_matrix4_identity );
/// Cleared once, with a warning, if this context cannot do shadow maps at all.
bool g_shadowsAvailable = true;
/// Set from the scene graph's changed callback: the geometry the atlases were built from has moved.
bool g_shadowGeometryDirty = true;
/// Set whenever a light is attached, detached or edited.
bool g_shadowLightsDirty = true;

void ShaderCache_releaseShadows();
void Shadow_sceneChanged();

const ShadowAssignment* ShaderCache_shadowsFor( const RendererLight& light ){
	const ShadowAssignments::const_iterator i = g_shadowAssignments.find( &light );
	return ( i == g_shadowAssignments.end() ) ? 0 : &( *i ).second;
}

// ============================================================================
// LTC tables for the area light pass (the GGX fit of github.com/selfshadow/ltc_code, see tools/ltc/README.md).
// gl/ltc_ggx.bin holds a 16 byte header (LTC1, width 64, height 64, table count 2, little-endian uint32), then
// both 64 x 64 RGBA float32 tables, entry a + 64 t at roughness index a and angle index t. Uploaded unchanged
// as one 64 x 128 texture, table 1 in rows 0-63 and table 2 in rows 64-127, so the payload is the image.
// ============================================================================

const std::size_t c_ltcTableSize = 64;
const std::size_t c_ltcTableCount = 2;
const std::size_t c_ltcHeaderSize = 16;
const std::size_t c_ltcPayloadSize = c_ltcTableSize * c_ltcTableSize * c_ltcTableCount * 4 * sizeof( float );
/// Above the five material textures and the two shadow atlases.
const GLint c_ltcTextureUnit = 7;
const GLint c_ltcTextureUnits = c_ltcTextureUnit + 1;

GLuint g_ltcTexture = 0;
/// The tables loaded on this context; without them the area pass shades diffuse only.
bool g_ltcAvailable = false;

inline std::uint32_t ltc_readUint32LE( const unsigned char* p ){
	return std::uint32_t( p[0] ) | ( std::uint32_t( p[1] ) << 8 ) | ( std::uint32_t( p[2] ) << 16 ) | ( std::uint32_t( p[3] ) << 24 );
}

/// \brief Reads and checks gl/ltc_ggx.bin. Returns 0 on success, or why it failed.
const char* ltc_loadFile( const char* filename, std::vector<float>& tables ){
	if ( !file_exists( filename ) ) {
		return "is missing";
	}
	if ( file_size( filename ) != c_ltcHeaderSize + c_ltcPayloadSize ) {
		return "is malformed (wrong size)";
	}
	FileInputStream file( filename );
	if ( file.failed() ) {
		return "cannot be opened";
	}
	unsigned char header[c_ltcHeaderSize];
	if ( file.read( reinterpret_cast<StreamBase::byte_type*>( header ), c_ltcHeaderSize ) != c_ltcHeaderSize ) {
		return "is malformed (short read)";
	}
	if ( header[0] != 'L' || header[1] != 'T' || header[2] != 'C' || header[3] != '1'
	  || ltc_readUint32LE( header + 4 ) != c_ltcTableSize || ltc_readUint32LE( header + 8 ) != c_ltcTableSize
	  || ltc_readUint32LE( header + 12 ) != c_ltcTableCount ) {
		return "is malformed (bad header)";
	}
	std::vector<unsigned char> payload( c_ltcPayloadSize );
	if ( file.read( reinterpret_cast<StreamBase::byte_type*>( payload.data() ), c_ltcPayloadSize ) != c_ltcPayloadSize ) {
		return "is malformed (short read)";
	}
	tables.resize( c_ltcPayloadSize / sizeof( float ) );
	for ( std::size_t i = 0; i < tables.size(); ++i )
	{
		const std::uint32_t bits = ltc_readUint32LE( payload.data() + i * sizeof( float ) );
		std::memcpy( &tables[i], &bits, sizeof( float ) );
	}
	return 0;
}

/// \brief Creates the LTC texture with the PBR programs. Any failure leaves area lights diffuse only, with one
/// warning per session; the load is retried on the next realise.
void ShaderCache_createLightingTables(){
	g_ltcAvailable = false;

	StringOutputStream filename( 256 );
	filename << GlobalRadiant().getAppPath() << "gl/ltc_ggx.bin";

	const char* reason = 0;
	std::vector<float> tables;
	GLint units = 0;
	gl().glGetIntegerv( GL_MAX_TEXTURE_IMAGE_UNITS, &units );
	if ( units < c_ltcTextureUnits ) {
		reason = "fewer than eight texture image units";
	}
	else if ( GlobalOpenGL().major_version < 3 && !QOpenGLContext::currentContext()->hasExtension( "GL_ARB_texture_float" ) ) {
		reason = "float textures (GL_ARB_texture_float or OpenGL 3.0) are unavailable";
	}
	else if ( const char* fileReason = ltc_loadFile( filename.c_str(), tables ) ) {
		reason = fileReason;
	}

	if ( reason != 0 ) {
		static bool warned = false;
		if ( !warned ) {
			warned = true;
			globalWarningStream() << "Lighting mode: " << filename.c_str() << ": " << reason << ", area lights shade diffuse only\n";
		}
		return;
	}

	gl().glGenTextures( 1, &g_ltcTexture );
	gl().glBindTexture( GL_TEXTURE_2D, g_ltcTexture );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	gl().glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
	gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, GLsizei( c_ltcTableSize ), GLsizei( c_ltcTableSize * c_ltcTableCount ), 0, GL_RGBA, GL_FLOAT, tables.data() );
	gl().glBindTexture( GL_TEXTURE_2D, 0 );
	GlobalOpenGL_debugAssertNoErrors();
	g_ltcAvailable = true;
}

void ShaderCache_releaseLightingTables(){
	if ( g_ltcTexture != 0 ) {
		gl().glDeleteTextures( 1, &g_ltcTexture );
		g_ltcTexture = 0;
	}
	g_ltcAvailable = false;
}

/// \brief Shared program for the additive PBR light passes (pbr_vp/pbr_fp).
/// Per-material factors are set by GLSLPBRMaterialProgram when a material's pass is enabled.
class GLSLPBRProgram : public GLProgram
{
public:
	GLuint m_program;
	GLint u_basecolor_factor;
	GLint u_metallic_factor;
	GLint u_roughness_factor;
	GLint u_view_origin;
	GLint u_light_origin;
	GLint u_light_direction;
	GLint u_light_color;
	GLint u_light_intensity;
	GLint u_light_radius;
	GLint u_light_cos_inner;
	GLint u_light_cos_outer;
	GLint u_light_type;
	GLint u_light_half_right;
	GLint u_light_half_up;
	GLint u_shadow_mode;
	// the cascade uniforms are named individually rather than declared as an array, because GLSL 1.20 forbids
	// indexing a uniform array with a non-constant in the fragment program
	static_assert( c_shadowCascadeCount == 3, "pbr_fp.glsl declares exactly three cascade uniforms" );
	GLint u_local_to_shadow[c_shadowCascadeCount];
	GLint u_shadow_uv[c_shadowCascadeCount];
	GLint u_sun_cascade_splits;
	GLint u_local_to_view_z;
	GLint u_shadow_texel_size;
	// The light and shadow uniforms above are written only by setLightParams and setShadowParams, which skip the upload
	// when the (light, localToWorld) pair matches the previous one (lighting-preview-perf D2). Anything else that writes
	// them must call resetUploadCache().
	const RendererLight* m_uploadedLight;
	Matrix4 m_uploadedTransform;

	GLSLPBRProgram() : m_program( 0 ), m_uploadedLight( 0 ), m_uploadedTransform( g_matrix4_identity ) {
	}

	/// Forgets the last upload. Called at the start of every OpenGLShaderCache::render (the viewer and the shadow
	/// assignments may have changed since) and when the program is created or destroyed.
	void resetUploadCache() {
		m_uploadedLight = 0;
	}

	void create(){
		resetUploadCache();
		m_program = gl().glCreateProgram();
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/pbr_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/pbr_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		gl().glBindAttribLocation( m_program, c_attr_TexCoord0, "attr_TexCoord0" );
		gl().glBindAttribLocation( m_program, c_attr_Tangent, "attr_Tangent" );
		gl().glBindAttribLocation( m_program, c_attr_Binormal, "attr_Binormal" );

		GLSLProgram_link( m_program );

		gl().glUseProgram( m_program );

		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_basecolormap" ), 0 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_normalmap" ), 1 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_metallicroughnessmap" ), 2 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_occlusionmap" ), 3 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_emissivemap" ), 4 );

		u_basecolor_factor = gl().glGetUniformLocation( m_program, "u_basecolor_factor" );
		u_metallic_factor = gl().glGetUniformLocation( m_program, "u_metallic_factor" );
		u_roughness_factor = gl().glGetUniformLocation( m_program, "u_roughness_factor" );
		u_view_origin = gl().glGetUniformLocation( m_program, "u_view_origin" );
		u_light_origin = gl().glGetUniformLocation( m_program, "u_light_origin" );
		u_light_direction = gl().glGetUniformLocation( m_program, "u_light_direction" );
		u_light_color = gl().glGetUniformLocation( m_program, "u_light_color" );
		u_light_intensity = gl().glGetUniformLocation( m_program, "u_light_intensity" );
		u_light_radius = gl().glGetUniformLocation( m_program, "u_light_radius" );
		u_light_cos_inner = gl().glGetUniformLocation( m_program, "u_light_cos_inner" );
		u_light_cos_outer = gl().glGetUniformLocation( m_program, "u_light_cos_outer" );
		u_light_type = gl().glGetUniformLocation( m_program, "u_light_type" );
		u_light_half_right = gl().glGetUniformLocation( m_program, "u_light_half_right" );
		u_light_half_up = gl().glGetUniformLocation( m_program, "u_light_half_up" );

		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_sun_shadow_atlas" ), 5 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_spot_shadow_atlas" ), 6 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_ltc_tables" ), c_ltcTextureUnit );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_ltc_available" ), g_ltcAvailable ? 1 : 0 );

		u_shadow_mode = gl().glGetUniformLocation( m_program, "u_shadow_mode" );
		u_local_to_shadow[0] = gl().glGetUniformLocation( m_program, "u_local_to_shadow0" );
		u_local_to_shadow[1] = gl().glGetUniformLocation( m_program, "u_local_to_shadow1" );
		u_local_to_shadow[2] = gl().glGetUniformLocation( m_program, "u_local_to_shadow2" );
		u_shadow_uv[0] = gl().glGetUniformLocation( m_program, "u_shadow_uv0" );
		u_shadow_uv[1] = gl().glGetUniformLocation( m_program, "u_shadow_uv1" );
		u_shadow_uv[2] = gl().glGetUniformLocation( m_program, "u_shadow_uv2" );
		u_sun_cascade_splits = gl().glGetUniformLocation( m_program, "u_sun_cascade_splits" );
		u_local_to_view_z = gl().glGetUniformLocation( m_program, "u_local_to_view_z" );
		u_shadow_texel_size = gl().glGetUniformLocation( m_program, "u_shadow_texel_size" );

		// both atlases are the same size, so the filter step is one constant for the whole program
		gl().glUniform1f( u_shadow_texel_size, 1.f / float( c_shadowAtlasSize ) );

		// validated only after the sampler units are assigned: this program mixes sampler2D and sampler2DShadow,
		// and validation fails while they all still default to texture unit 0
		GLSLProgram_validate( m_program );

		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
		resetUploadCache();
	}

	void enable() override {
		gl().glUseProgram( m_program );

		gl().glEnableVertexAttribArray( c_attr_TexCoord0 );
		gl().glEnableVertexAttribArray( c_attr_Tangent );
		gl().glEnableVertexAttribArray( c_attr_Binormal );

		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "enable pbr" );
	}

	void disable() override {
		gl().glUseProgram( 0 );

		gl().glDisableVertexAttribArray( c_attr_TexCoord0 );
		gl().glDisableVertexAttribArray( c_attr_Tangent );
		gl().glDisableVertexAttribArray( c_attr_Binormal );

		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "disable pbr" );
	}

	void setMaterial( const Vector4& baseColorFactor, float metallicFactor, float roughnessFactor ){
		gl().glUniform4f( u_basecolor_factor, baseColorFactor.x(), baseColorFactor.y(), baseColorFactor.z(), baseColorFactor.w() );
		gl().glUniform1f( u_metallic_factor, metallicFactor );
		gl().glUniform1f( u_roughness_factor, roughnessFactor );
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}

	void setLightParams( const Vector3& viewer, const Matrix4& localToWorld, const RendererLight& light ) override {
		setLightParams( viewer, localToWorld, light, light.params() );
	}

	void setLightParams( const Vector3& viewer, const Matrix4& localToWorld, const RendererLight& light, const RendererLightParams& params ) override {
		// the uniforms depend only on the light, localToWorld, the viewer and the shadow assignment; the last two are
		// fixed for a render call, which resets the cache
		if ( m_uploadedLight == &light && matrix4_equal( m_uploadedTransform, localToWorld ) ) {
			return;
		}
		m_uploadedLight = &light;
		m_uploadedTransform = localToWorld;
		++g_count_lightUploads;

		const Vector3& colour = light.colour();
		// every brush under Q3 is in world space; the identity skips the inverse, and multiplying by it is exact anyway
		const bool identity = matrix4_equal( localToWorld, g_matrix4_identity );

		Vector3 localLight( params.origin );
		Vector3 localViewer( viewer );
		Vector3 localDirection( params.direction );
		Vector3 localHalfRight( params.right );
		Vector3 localHalfUp( params.up );
		if ( !identity ) {
			Matrix4 world2local( localToWorld );
			matrix4_affine_invert( world2local );
			matrix4_transform_point( world2local, localLight );
			matrix4_transform_point( world2local, localViewer );
			localDirection = matrix4_transformed_direction( world2local, params.direction );
			// the rectangle's half-extent axes, not normalised: their length is the half width and half height
			localHalfRight = matrix4_transformed_direction( world2local, params.right );
			localHalfUp = matrix4_transformed_direction( world2local, params.up );
		}
		if ( vector3_length_squared( localDirection ) > 0 ) {
			vector3_normalise( localDirection );
		}

		gl().glUniform3f( u_view_origin, localViewer.x(), localViewer.y(), localViewer.z() );
		gl().glUniform3f( u_light_origin, localLight.x(), localLight.y(), localLight.z() );
		gl().glUniform3f( u_light_direction, localDirection.x(), localDirection.y(), localDirection.z() );
		gl().glUniform3f( u_light_color, colour.x(), colour.y(), colour.z() );
		gl().glUniform1f( u_light_intensity, params.intensity );
		gl().glUniform1f( u_light_radius, params.radius );
		gl().glUniform1f( u_light_cos_inner, params.cosInner );
		gl().glUniform1f( u_light_cos_outer, params.cosOuter );
		gl().glUniform1i( u_light_type, params.type == RendererLightParams::eArea ? 4 : params.type == RendererLightParams::eSun ? 3
		                                                                            : params.type == RendererLightParams::eSpot  ? 2
		                                                                                                                         : 1 );
		gl().glUniform3f( u_light_half_right, localHalfRight.x(), localHalfRight.y(), localHalfRight.z() );
		gl().glUniform3f( u_light_half_up, localHalfUp.x(), localHalfUp.y(), localHalfUp.z() );

		setShadowParams( localToWorld, identity, light, params );

		GlobalOpenGL_debugAssertNoErrors();
	}

	/// Shading is in object space, so the light space matrices are composed per transform here rather than being
	/// uploaded once per light.
	void setShadowParams( const Matrix4& localToWorld, bool identity, const RendererLight& light, const RendererLightParams& params ) {
		const ShadowAssignment* shadow = params.castsShadows ? ShaderCache_shadowsFor( light ) : 0;
		if ( shadow == 0 ) {
			gl().glUniform1i( u_shadow_mode, 0 );
			return;
		}

		for ( std::size_t i = 0; i < shadow->cascades; ++i )
		{
			const Matrix4 localToShadow = identity ? shadow->worldToShadow[i] : matrix4_multiplied_by_matrix4( shadow->worldToShadow[i], localToWorld );
			gl().glUniformMatrix4fv( u_local_to_shadow[i], 1, GL_FALSE, reinterpret_cast<const float*>( &localToShadow ) );
			gl().glUniform4f( u_shadow_uv[i], shadow->uvScaleOffset[i].x(), shadow->uvScaleOffset[i].y(),
			                  shadow->uvScaleOffset[i].z(), shadow->uvScaleOffset[i].w() );
		}

		if ( shadow->sun ) {
			// cascade selection needs view space depth: the third row of localToView dotted with the position
			const Matrix4 localToView = identity ? g_shadowCameraView : matrix4_multiplied_by_matrix4( g_shadowCameraView, localToWorld );
			gl().glUniform4f( u_local_to_view_z, localToView[2], localToView[6], localToView[10], localToView[14] );
			gl().glUniform3f( u_sun_cascade_splits, shadow->splits[0], shadow->splits[1], shadow->splits[2] );
		}

		gl().glUniform1i( u_shadow_mode, shadow->sun ? 2 : 1 );
	}
};

GLSLPBRProgram g_pbrGLSL;

/// the transpose of the camera view's rotation, column-major: turns eye-space normals back to world space. Set from the modelview
/// passed to OpenGLShaderCache::render on every frame, whatever the shadow preference (sky-environment-light, design decision 2).
float g_pbrEyeToWorld[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };

/// \brief Shared program for the PBR base pass (emissive + ambient + sky), pbr_base_vp/pbr_base_fp.
/// The base, additive-emitter and opaque-emitter passes share it, so every enable() sets the sky coefficients explicitly.
class GLSLPBRBaseProgram : public GLProgram
{
public:
	GLuint m_program;
	GLint u_basecolor_factor;
	GLint u_emissive_factor;
	GLint u_emissive_strength;
	GLint u_ambient;
	GLint u_metallic_factor;
	GLint u_sky_sh;
	GLint u_eye_to_world;

	GLSLPBRBaseProgram() : m_program( 0 ){
	}

	void create(){
		m_program = gl().glCreateProgram();
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/pbr_base_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/pbr_base_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );
		GLSLProgram_validate( m_program );

		gl().glUseProgram( m_program );

		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_basecolormap" ), 0 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_normalmap" ), 1 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_metallicroughnessmap" ), 2 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_occlusionmap" ), 3 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_emissivemap" ), 4 );

		u_basecolor_factor = gl().glGetUniformLocation( m_program, "u_basecolor_factor" );
		u_emissive_factor = gl().glGetUniformLocation( m_program, "u_emissive_factor" );
		u_emissive_strength = gl().glGetUniformLocation( m_program, "u_emissive_strength" );
		u_ambient = gl().glGetUniformLocation( m_program, "u_ambient" );
		u_metallic_factor = gl().glGetUniformLocation( m_program, "u_metallic_factor" );
		u_sky_sh = gl().glGetUniformLocation( m_program, "u_sky_sh" );
		u_eye_to_world = gl().glGetUniformLocation( m_program, "u_eye_to_world" );

		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}

	void enable() override {
		gl().glUseProgram( m_program );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "enable pbr base" );
	}

	void disable() override {
		gl().glUseProgram( 0 );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "disable pbr base" );
	}

	/// \p sky is nine RGB coefficients c_i = A_l L_lm / pi (SkyEnvironment_baseCoefficients or SkyEnvironment_zeroCoefficients)
	void setMaterial( const Vector4& baseColorFactor, const Vector3& emissiveFactor, float emissiveStrength, float ambient, float metallicFactor, const float* sky ) {
		gl().glUniform4f( u_basecolor_factor, baseColorFactor.x(), baseColorFactor.y(), baseColorFactor.z(), baseColorFactor.w() );
		gl().glUniform3f( u_emissive_factor, emissiveFactor.x(), emissiveFactor.y(), emissiveFactor.z() );
		gl().glUniform1f( u_emissive_strength, emissiveStrength );
		gl().glUniform1f( u_ambient, ambient );
		gl().glUniform1f( u_metallic_factor, metallicFactor );
		gl().glUniform3fv( u_sky_sh, 9, sky );
		gl().glUniformMatrix3fv( u_eye_to_world, 1, GL_FALSE, g_pbrEyeToWorld );
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
};

GLSLPBRBaseProgram g_pbrBaseGLSL;

/// \brief Depth-only program for the shadow caster pass (shadow_vp/shadow_fp).
class GLSLShadowProgram : public GLProgram
{
public:
	GLuint m_program;
	GLint u_alpha_ref;
	GLint u_alpha_func;

	GLSLShadowProgram() : m_program( 0 ), u_alpha_ref( -1 ), u_alpha_func( -1 ){
	}

	void create(){
		m_program = gl().glCreateProgram();
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/shadow_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/shadow_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		gl().glBindAttribLocation( m_program, c_attr_TexCoord0, "attr_TexCoord0" );

		GLSLProgram_link( m_program );
		GLSLProgram_validate( m_program );

		gl().glUseProgram( m_program );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_basecolormap" ), 0 );
		u_alpha_ref = gl().glGetUniformLocation( m_program, "u_alpha_ref" );
		u_alpha_func = gl().glGetUniformLocation( m_program, "u_alpha_func" );
		gl().glUniform1f( u_alpha_ref, 0.f );
		gl().glUniform1i( u_alpha_func, 0 );
		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
	}

	bool created() const {
		return m_program != 0;
	}

	void enable() override {
		gl().glUseProgram( m_program );
		gl().glEnableVertexAttribArray( c_attr_TexCoord0 );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "enable shadow" );
	}

	void disable() override {
		gl().glUseProgram( 0 );
		gl().glDisableVertexAttribArray( c_attr_TexCoord0 );
		GlobalOpenGL_debugAssertNoErrors();
		debug_string( "disable shadow" );
	}

	/// The material's preview alpha test: eAlways disables it; otherwise the caster discards the texels that fail it.
	void setAlphaTest( IShader::EAlphaFunc func, float ref ){
		const int mode = func == IShader::eGreater ? 1
		               : func == IShader::eLess ? 2
		               : func == IShader::eGEqual ? 3
		               : 0;
		gl().glUniform1i( u_alpha_func, mode );
		gl().glUniform1f( u_alpha_ref, ref );
	}

	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
};

GLSLShadowProgram g_shadowGLSL;

/// 1 x 1 white texture: the occlusion map of the opaque emitter pass, which has none
GLuint g_pbrWhiteTexture = 0;

void ShaderCache_createWhiteTexture(){
	const unsigned char white[4] = { 255, 255, 255, 255 };
	gl().glGenTextures( 1, &g_pbrWhiteTexture );
	gl().glBindTexture( GL_TEXTURE_2D, g_pbrWhiteTexture );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white );
	gl().glBindTexture( GL_TEXTURE_2D, 0 );
	GlobalOpenGL_debugAssertNoErrors();
}

/// \brief Per-material front for the shared PBR programs.
/// The render loop enables a pass's program when the pass is reached; this sets the material's factors then.
class GLSLPBRMaterialProgram final : public GLProgram
{
public:
	enum EPass
	{
		eLight,           ///< one additive light pass per light (pbr_fp)
		eBase,            ///< base pass of a lit material: emissive + ambient (pbr_base_fp)
		eAdditiveEmitter, ///< all-additive emitter: the emissive alone, ambient 0, blended onto the frame (pbr_base_fp)
		eOpaqueEmitter,   ///< opaque nolightmap emitter: base colour fullbright + emissive, "ambient" 1 (pbr_base_fp)
	};
private:
	IShader& m_material;
	const EPass m_pass;
public:
	GLSLPBRMaterialProgram( IShader& material, EPass pass ) : m_material( material ), m_pass( pass ){
	}
	void enable() override {
		switch ( m_pass )
		{
		case eLight:
			g_pbrGLSL.enable();
			g_pbrGLSL.setMaterial( m_material.getBaseColorFactor(), m_material.getMetallicFactor(), m_material.getRoughnessFactor() );
			break;
		case eBase:
			g_pbrBaseGLSL.enable();
			g_pbrBaseGLSL.setMaterial( m_material.getBaseColorFactor(), m_material.getEmissiveFactor(), m_material.getEmissiveStrength(), Camera_lightingAmbient(),
			                           m_material.getMetallicFactor(), SkyEnvironment_baseCoefficients() );
			break;
		case eAdditiveEmitter:
			// the emissive map is bound as the base colour too, so the output alpha is the emissive texel's alpha,
			// which a GL_SRC_ALPHA GL_ONE stage blends with
			g_pbrBaseGLSL.enable();
			g_pbrBaseGLSL.setMaterial( Vector4( 1, 1, 1, 1 ), m_material.getEmissiveFactor(), m_material.getEmissiveStrength(), 0, 0, SkyEnvironment_zeroCoefficients() );
			break;
		case eOpaqueEmitter:
			g_pbrBaseGLSL.enable();
			g_pbrBaseGLSL.setMaterial( m_material.getBaseColorFactor(), m_material.getEmissiveFactor(), m_material.getEmissiveStrength(), 1, 0, SkyEnvironment_zeroCoefficients() );
			break;
		}
	}
	void disable() override {
		if ( m_pass == eLight ) {
			g_pbrGLSL.disable();
		}
		else
		{
			g_pbrBaseGLSL.disable();
		}
	}
	void setParameters( const Vector3& viewer, const Matrix4& localToWorld, const Vector3& origin, const Vector3& colour, const Matrix4& world2light ) override {
	}
	void setLightParams( const Vector3& viewer, const Matrix4& localToWorld, const RendererLight& light ) override {
		if ( m_pass == eLight ) {
			g_pbrGLSL.setLightParams( viewer, localToWorld, light );
		}
	}
	void setLightParams( const Vector3& viewer, const Matrix4& localToWorld, const RendererLight& light, const RendererLightParams& params ) override {
		if ( m_pass == eLight ) {
			g_pbrGLSL.setLightParams( viewer, localToWorld, light, params );
		}
	}
	/// additive light passes commute, and g_pbrGLSL caches its light uniforms, so they are drawn grouped by light
	bool lightMajor() const override {
		return m_pass == eLight;
	}
};

/// \brief The camera's view for the resolve's fog, taken in OpenGLShaderCache::render (the resolve runs inside that call).
struct FogView
{
	Matrix4 clipToWorld = g_matrix4_identity;
	Vector3 eye = Vector3( 0, 0, 0 );
	Vector3 forward = Vector3( 1, 0, 0 );
};
FogView g_fogView;

/// \brief HDR resolve: exposure, Uncharted 2 (Hable) tonemap, sRGB encode, fog in display space (tonemap_vp/tonemap_fp).
class GLSLTonemapProgram
{
public:
	GLuint m_program;
	GLint u_exposure;
	GLint u_volume_count;
	GLint u_clip_to_world;
	GLint u_eye;
	GLint u_forward;
	GLuint m_volumeTexture = 0;

	GLSLTonemapProgram() : m_program( 0 ){
	}

	void create(){
		m_program = gl().glCreateProgram();
		{
			StringOutputStream filename( 256 );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/tonemap_vp.glsl" ), GL_VERTEX_SHADER );
			createShader( m_program, filename( GlobalRadiant().getAppPath(), "gl/tonemap_fp.glsl" ), GL_FRAGMENT_SHADER );
		}

		GLSLProgram_link( m_program );
		GLSLProgram_validate( m_program );

		gl().glUseProgram( m_program );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_hdr" ), 0 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_depth" ), 1 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_sky_depth" ), 2 );
		gl().glUniform1i( gl().glGetUniformLocation( m_program, "u_volumes" ), 3 );
		u_exposure = gl().glGetUniformLocation( m_program, "u_exposure" );
		u_volume_count = gl().glGetUniformLocation( m_program, "u_volume_count" );
		u_clip_to_world = gl().glGetUniformLocation( m_program, "u_clip_to_world" );
		u_eye = gl().glGetUniformLocation( m_program, "u_eye" );
		u_forward = gl().glGetUniformLocation( m_program, "u_forward" );
		gl().glUseProgram( 0 );

		GlobalOpenGL_debugAssertNoErrors();
	}

	void destroy(){
		gl().glDeleteProgram( m_program );
		m_program = 0;
		if ( m_volumeTexture != 0 ) {
			gl().glDeleteTextures( 1, &m_volumeTexture );
			m_volumeTexture = 0;
		}
	}

	bool created() const {
		return m_program != 0;
	}

	/// Uploads the fog volumes with this frame's eye term on texture unit 3; returns how many the resolve fogs (0 skips the fog).
	int uploadVolumes() {
		const std::vector<fogvolume::Volume>& volumes = FogVolumes_volumes();
		const int count = Camera_lightingFog() ? int( std::min<std::size_t>( volumes.size(), fogvolume::c_maxVolumes ) ) : 0;
		if ( count == 0 ) {
			return 0;
		}
		const std::vector<float> texels = fogvolume::PackVolumes( volumes, fogvolume::V3( g_fogView.eye[0], g_fogView.eye[1], g_fogView.eye[2] ) );
		gl().glActiveTexture( GL_TEXTURE3 );
		if ( m_volumeTexture == 0 ) {
			gl().glGenTextures( 1, &m_volumeTexture );
			gl().glBindTexture( GL_TEXTURE_2D, m_volumeTexture );
			gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
			gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
			gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
			gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		}
		gl().glBindTexture( GL_TEXTURE_2D, m_volumeTexture );
		gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, fogvolume::c_texWidth, fogvolume::c_maxVolumes, 0, GL_RGBA, GL_FLOAT, texels.data() );
		gl().glActiveTexture( GL_TEXTURE0 );
		return count;
	}

	/// Draws the full-screen quad; all touched GL state is restored afterwards, the program is left unbound.
	void draw( GLuint hdrTexture, GLuint depthTexture, GLuint skyDepthTexture, float exposure ) {
		gl().glPushAttrib( GL_ENABLE_BIT | GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT | GL_POLYGON_BIT | GL_CURRENT_BIT );

		// the pass writes the scene's depth into the window target, whatever its multisampling, in place of a blit
		gl().glEnable( GL_DEPTH_TEST );
		gl().glDepthFunc( GL_ALWAYS );
		gl().glDepthMask( GL_TRUE );
		gl().glDisable( GL_BLEND );
		gl().glDisable( GL_ALPHA_TEST );
		gl().glDisable( GL_CULL_FACE );
		gl().glDisable( GL_LIGHTING );
		gl().glDisable( GL_FOG );
		gl().glDisable( GL_POLYGON_STIPPLE );
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
		gl().glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

		gl().glActiveTexture( GL_TEXTURE2 );
		gl().glBindTexture( GL_TEXTURE_2D, skyDepthTexture );
		gl().glActiveTexture( GL_TEXTURE1 );
		gl().glBindTexture( GL_TEXTURE_2D, depthTexture );
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );
		gl().glBindTexture( GL_TEXTURE_2D, hdrTexture );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );

		const int volumes = uploadVolumes();

		gl().glUseProgram( m_program );
		gl().glUniform1f( u_exposure, exposure );
		gl().glUniform1f( u_volume_count, float( volumes ) );
		if ( volumes != 0 ) {
			gl().glUniformMatrix4fv( u_clip_to_world, 1, GL_FALSE, reinterpret_cast<const float*>( &g_fogView.clipToWorld ) );
			gl().glUniform3f( u_eye, g_fogView.eye[0], g_fogView.eye[1], g_fogView.eye[2] );
			gl().glUniform3f( u_forward, g_fogView.forward[0], g_fogView.forward[1], g_fogView.forward[2] );
		}

		gl().glBegin( GL_QUADS );
		gl().glVertex3f( -1, -1, 0 );
		gl().glVertex3f( 1, -1, 0 );
		gl().glVertex3f( 1, 1, 0 );
		gl().glVertex3f( -1, 1, 0 );
		gl().glEnd();

		gl().glUseProgram( 0 );

		gl().glActiveTexture( GL_TEXTURE3 );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glActiveTexture( GL_TEXTURE2 );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glActiveTexture( GL_TEXTURE1 );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glActiveTexture( GL_TEXTURE0 );

		gl().glPopAttrib();

		GlobalOpenGL_debugAssertNoErrors();
	}
};

GLSLTonemapProgram g_tonemapGLSL;

RenderResolveHook* g_resolveHook = 0;

void ShaderCache_setResolveHook( RenderResolveHook* hook ){
	g_resolveHook = hook;
}

void ShaderCache_drawTonemap( unsigned int hdrTexture, unsigned int depthTexture, unsigned int skyDepthTexture, float exposure ) {
	if ( g_tonemapGLSL.created() ) {
		g_tonemapGLSL.draw( hdrTexture, depthTexture, skyDepthTexture, exposure );
	}
}



bool g_vertexArray_enabled = false;
bool g_normalArray_enabled = false;
bool g_texcoordArray_enabled = false;
bool g_colorArray_enabled = false;

inline bool OpenGLState_less( const OpenGLState& self, const OpenGLState& other ){
	//! Sort by sort-order override.
	if ( self.m_sort != other.m_sort ) {
		return self.m_sort < other.m_sort;
	}
	//! Sort by texture handle.
	if ( self.m_texture != other.m_texture ) {
		return self.m_texture < other.m_texture;
	}
	if ( self.m_texture1 != other.m_texture1 ) {
		return self.m_texture1 < other.m_texture1;
	}
	if ( self.m_texture2 != other.m_texture2 ) {
		return self.m_texture2 < other.m_texture2;
	}
	if ( self.m_texture3 != other.m_texture3 ) {
		return self.m_texture3 < other.m_texture3;
	}
	if ( self.m_texture4 != other.m_texture4 ) {
		return self.m_texture4 < other.m_texture4;
	}
	if ( self.m_texture5 != other.m_texture5 ) {
		return self.m_texture5 < other.m_texture5;
	}
	if ( self.m_texture6 != other.m_texture6 ) {
		return self.m_texture6 < other.m_texture6;
	}
	if ( self.m_texture7 != other.m_texture7 ) {
		return self.m_texture7 < other.m_texture7;
	}
	if ( self.m_textureSkyBox != other.m_textureSkyBox ) {
		return self.m_textureSkyBox < other.m_textureSkyBox;
	}
	//! Sort by state bit-vector.
	if ( self.m_state != other.m_state ) {
		return self.m_state < other.m_state;
	}
	//! Comparing address makes sure states are never equal.
	return &self < &other;
}

void OpenGLState_constructDefault( OpenGLState& state ){
	state.m_state = RENDER_DEFAULT;

	state.m_texture = 0;
	state.m_texture1 = 0;
	state.m_texture2 = 0;
	state.m_texture3 = 0;
	state.m_texture4 = 0;
	state.m_texture5 = 0;
	state.m_texture6 = 0;
	state.m_texture7 = 0;
	state.m_textureSkyBox = 0;

	state.m_colour[0] = 1;
	state.m_colour[1] = 1;
	state.m_colour[2] = 1;
	state.m_colour[3] = 1;

	state.m_depthfunc = GL_LESS;

	state.m_blend_src = GL_SRC_ALPHA;
	state.m_blend_dst = GL_ONE_MINUS_SRC_ALPHA;

	state.m_alphafunc = GL_ALWAYS;
	state.m_alpharef = 0;

	state.m_linewidth = 1;
	state.m_pointsize = 1;

	state.m_linestipple_factor = 1;
	state.m_linestipple_pattern = 0xaaaa;

	state.m_fog = OpenGLFogState();
}




/// \brief A container of Renderable references.
/// May contain the same Renderable multiple times, with different transforms.
/// \brief Dense indices for the attached lights, the key light-pass entries are sorted by (lighting-preview-perf D1):
/// the attached lights in address order. Rebuilt at the start of a render after a light was attached or detached; it has
/// its own flag because OpenGLShaderCache::m_lightsChanged is also set by every light edit and cleared lazily.
std::vector<const RendererLight*> g_lightIndexTable;
bool g_lightIndexDirty = true;

/// Set to 1 to check that every flushed light-major bucket comes out grouped by light, and to print the time the sort
/// takes in one frame (lighting-preview-perf task 2.1).
#define LIGHT_SORT_DEBUG 0

class OpenGLStateBucket
{
public:
	struct RenderTransform
	{
		const Matrix4* m_transform;
		const OpenGLRenderable *m_renderable;
		const RendererLight* m_light;

		RenderTransform( const OpenGLRenderable& renderable, const Matrix4& transform, const RendererLight* light )
			: m_transform( &transform ), m_renderable( &renderable ), m_light( light ){
		}
	};

	typedef std::vector<RenderTransform> Renderables;

private:

	OpenGLState m_state;
	Renderables m_renderables;

public:
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& modelview, const RendererLight* light = 0 ){
		m_renderables.push_back( RenderTransform( renderable, modelview, light ) );
	}

	OpenGLState& state(){
		return m_state;
	}

	void render( OpenGLState& current, unsigned int globalstate, const Vector3& viewer );
};

#define LIGHT_SHADER_DEBUG 0

#if LIGHT_SHADER_DEBUG
typedef std::vector<Shader*> LightDebugShaders;
LightDebugShaders g_lightDebugShaders;
#endif

class OpenGLStateLess
{
public:
	bool operator()( const OpenGLState& self, const OpenGLState& other ) const {
		return OpenGLState_less( self, other );
	}
};

typedef ConstReference<OpenGLState> OpenGLStateReference;
typedef std::map<OpenGLStateReference, OpenGLStateBucket*, OpenGLStateLess> OpenGLStates;
OpenGLStates g_state_sorted;

class OpenGLStateBucketAdd
{
	OpenGLStateBucket& m_bucket;
	const OpenGLRenderable& m_renderable;
	const Matrix4& m_modelview;
public:
	using func = void(const RendererLight&);

	OpenGLStateBucketAdd( OpenGLStateBucket& bucket, const OpenGLRenderable& renderable, const Matrix4& modelview ) :
		m_bucket( bucket ), m_renderable( renderable ), m_modelview( modelview ){
	}
	void operator()( const RendererLight& light ){
		m_bucket.addRenderable( m_renderable, m_modelview, &light );
	}
};

class CountLights
{
	std::size_t m_count;
public:
	using func = void(RendererLight&);

	CountLights() : m_count( 0 ){
	}
	void operator()( const RendererLight& light ){
		++m_count;
	}
	std::size_t count() const {
		return m_count;
	}
};

class OpenGLShader final : public Shader
{
	typedef std::list<OpenGLStateBucket*> Passes;
	Passes m_passes;
	IShader* m_shader;
	std::size_t m_used;
	ModuleObservers m_observers;
	GLSLPBRMaterialProgram* m_pbrLightProgram;
	GLSLPBRMaterialProgram* m_pbrBaseProgram;
	GLSLSkyLitMaterialProgram* m_skyLitProgram;
public:
	OpenGLShader() : m_shader( 0 ), m_used( 0 ), m_pbrLightProgram( 0 ), m_pbrBaseProgram( 0 ), m_skyLitProgram( 0 ) {
	}
	~OpenGLShader() = default;
	void construct( const char* name );
	void destroy(){
		if ( m_shader ) {
			m_shader->DecRef();
		}
		m_shader = 0;

		for ( auto *bucket : m_passes )
		{
			delete bucket;
		}
		m_passes.clear();

		delete m_pbrLightProgram;
		m_pbrLightProgram = 0;
		delete m_pbrBaseProgram;
		m_pbrBaseProgram = 0;
		delete m_skyLitProgram;
		m_skyLitProgram = 0;
	}
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& modelview, const LightList* lights ) override {
		for ( auto *bucket : m_passes )
		{
#if LIGHT_SHADER_DEBUG
			if ( ( bucket->state().m_state & RENDER_BUMP ) != 0 ) {
				if ( lights != 0 ) {
					CountLights counter;
					lights->forEachLight( makeCallback( counter ) );
					globalOutputStream() << "count = " << counter.count() << '\n';
					for ( std::size_t i = 0; i < counter.count(); ++i )
					{
						g_lightDebugShaders[counter.count()]->addRenderable( renderable, modelview );
					}
				}
			}
			else
#else
			if ( ( bucket->state().m_state & RENDER_BUMP ) != 0 ) {
				if ( lights != 0 ) {
					OpenGLStateBucketAdd add( *bucket, renderable, modelview );
					lights->forEachLight( makeCallback( add ) );
				}
			}
			else
#endif
			{
				bucket->addRenderable( renderable, modelview );
			}
		}
	}
	void incrementUsed() override {
		if ( ++m_used == 1 && m_shader != 0 ) {
			m_shader->SetInUse( true );
		}
	}
	void decrementUsed() override {
		if ( --m_used == 0 && m_shader != 0 ) {
			m_shader->SetInUse( false );
		}
	}
	bool realised() const {
		return m_shader != 0;
	}
	void attach( ModuleObserver& observer ) override {
		if ( realised() ) {
			observer.realise();
		}
		m_observers.attach( observer );
	}
	void detach( ModuleObserver& observer ) override {
		if ( realised() ) {
			observer.unrealise();
		}
		m_observers.detach( observer );
	}
	void realise( const CopiedString& name ){
		construct( name.c_str() );

		if ( m_used != 0 && m_shader != 0 ) {
			m_shader->SetInUse( true );
		}

		for ( auto *bucket : m_passes )
		{
			g_state_sorted.insert( OpenGLStates::value_type( OpenGLStateReference( bucket->state() ), bucket ) );
		}

		m_observers.realise();
	}
	void unrealise(){
		m_observers.unrealise();

		for ( auto *bucket : m_passes )
		{
			g_state_sorted.erase( OpenGLStateReference( bucket->state() ) );
		}

		destroy();
	}
	qtexture_t& getTexture() const override {
		ASSERT_NOTNULL( m_shader );
		return *m_shader->getTexture();
	}
	unsigned int getFlags() const override {
		ASSERT_NOTNULL( m_shader );
		return m_shader->getFlags();
	}
	IShader& getShader() const {
		ASSERT_NOTNULL( m_shader );
		return *m_shader;
	}
	/// False for the hardcoded states ($WIRE, clipper overlay, component handles), which have no material.
	bool hasShader() const {
		return m_shader != 0;
	}
	OpenGLState& appendDefaultPass(){
		m_passes.push_back( new OpenGLStateBucket );
		OpenGLState& state = m_passes.back()->state();
		OpenGLState_constructDefault( state );
		return state;
	}
};


inline bool lightEnabled( const RendererLight& light, const LightCullable& cullable ){
	return cullable.testLight( light );
}

typedef std::set<RendererLight*> RendererLights;

#define DEBUG_LIGHT_SYNC 0

class LinearLightList : public LightList
{
	LightCullable& m_cullable;
	RendererLights& m_allLights;
	Callback<void()> m_evaluateChanged;

	typedef std::list<RendererLight*> Lights;
	mutable Lights m_lights;
	mutable bool m_lightsChanged;
public:
	LinearLightList( LightCullable& cullable, RendererLights& lights, const Callback<void()>& evaluateChanged ) :
		m_cullable( cullable ), m_allLights( lights ), m_evaluateChanged( evaluateChanged ){
		m_lightsChanged = true;
	}
	void evaluateLights() const override {
		m_evaluateChanged();
		if ( m_lightsChanged ) {
			m_lightsChanged = false;

			m_lights.clear();
			m_cullable.clearLights();
			for ( auto *light : m_allLights )
			{
				if ( lightEnabled( *light, m_cullable ) ) {
					m_lights.push_back( light );
					m_cullable.insertLight( *light );
				}
			}
		}
#if ( DEBUG_LIGHT_SYNC )
		else
		{
			Lights lights;
			for ( auto *light : m_allLights )
			{
				if ( lightEnabled( *light, m_cullable ) ) {
					lights.push_back( light );
				}
			}
			ASSERT_MESSAGE(
			    !std::lexicographical_compare( lights.begin(), lights.end(), m_lights.begin(), m_lights.end() )
			    && !std::lexicographical_compare( m_lights.begin(), m_lights.end(), lights.begin(), lights.end() ),
			    "lights out of sync"
			);
		}
#endif
	}
	void forEachLight( const RendererLightCallback& callback ) const override {
		evaluateLights();

		for ( const auto *light : m_lights )
		{
			callback( *light );
		}
	}
	void lightsChanged() const override {
		m_lightsChanged = true;
	}
};

inline void setFogState( const OpenGLFogState& state ){
	gl().glFogi( GL_FOG_MODE, state.mode );
	gl().glFogf( GL_FOG_DENSITY, state.density );
	gl().glFogf( GL_FOG_START, state.start );
	gl().glFogf( GL_FOG_END, state.end );
	gl().glFogi( GL_FOG_INDEX, state.index );
	gl().glFogfv( GL_FOG_COLOR, vector4_to_array( state.colour ) );
}

#define DEBUG_SHADERS 0
void OpenGLState_apply( const OpenGLState& self, OpenGLState& current, unsigned int globalstate );

class OpenGLShaderCache final : public ShaderCache, public TexturesCacheObserver, public ModuleObserver
{
	class CreateOpenGLShader
	{
		OpenGLShaderCache* m_cache;
	public:
		explicit CreateOpenGLShader( OpenGLShaderCache* cache = 0 )
			: m_cache( cache ){
		}
		OpenGLShader* construct( const CopiedString& name ){
			auto *shader = new OpenGLShader;
			if ( m_cache->realised() ) {
				shader->realise( name );
			}
			return shader;
		}
		void destroy( OpenGLShader* shader ){
			if ( m_cache->realised() ) {
				shader->unrealise();
			}
			delete shader;
		}
	};

	typedef HashedCache<CopiedString, OpenGLShader, HashString, std::equal_to<CopiedString>, CreateOpenGLShader> Shaders;
	Shaders m_shaders;
	std::size_t m_unrealised;

	bool m_lightingEnabled;

public:
	OpenGLShaderCache() :
		m_shaders( CreateOpenGLShader( this ) ),
		m_unrealised( 3 ), // wait until shaders, gl-context and textures are realised before creating any render-states
		m_lightingEnabled( true ),
		m_lightsChanged( true ),
		m_traverseRenderablesMutex( false ){
	}
	~OpenGLShaderCache(){
		for ( auto& shader : m_shaders )
		{
			globalOutputStream() << "leaked shader: " << Quoted( shader.key ) << '\n';
		}
	}
	Shader* capture( const char* name ) override {
		ASSERT_MESSAGE( name[0] == '$'
		                || *name == '['
		                || *name == '<'
		                || *name == '('
		                || *name == '{'
		                || strchr( name, '\\' ) == 0, "shader name contains invalid characters: " << Quoted( name ) );
#if DEBUG_SHADERS
		globalOutputStream() << "shaders capture: " << Quoted( name ) << '\n';
#endif
		return m_shaders.capture( name ).get();
	}
	void release( const char *name ) override {
#if DEBUG_SHADERS
		globalOutputStream() << "shaders release: " << Quoted( name ) << '\n';
#endif
		m_shaders.release( name );
	}
	void render( RenderStateFlags globalstate, const Matrix4& modelview, const Matrix4& projection, const Vector3& viewer ) override {
		gl().glMatrixMode( GL_PROJECTION );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &projection ) );
#if 0
		//qglGetFloatv( GL_PROJECTION_MATRIX, reinterpret_cast<float*>( &projection ) );
#endif

		gl().glMatrixMode( GL_MODELVIEW );
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &modelview ) );
#if 0
		//qglGetFloatv( GL_MODELVIEW_MATRIX, reinterpret_cast<float*>( &modelview ) );
#endif
		// the base pass's eye-to-world rotation: the transpose of the view's upper 3 x 3, column-major
		for ( int column = 0; column < 3; ++column ) {
			for ( int row = 0; row < 3; ++row ) {
				g_pbrEyeToWorld[column * 3 + row] = modelview[row * 4 + column];
			}
		}
		// the resolve's fog: clip space to world, the eye and the view direction (the camera looks down eye -Z)
		g_fogView.clipToWorld = matrix4_full_inverse( matrix4_multiplied_by_matrix4( projection, modelview ) );
		g_fogView.eye = viewer;
		g_fogView.forward = vector3_normalised( Vector3( -modelview[2], -modelview[6], -modelview[10] ) );

		ASSERT_MESSAGE( realised(), "render states are not realised" );

		if ( ( globalstate & RENDER_BUMP ) != 0 && lightingEnabled() && ShaderCache_pbrGame() ) {
			g_stats_pbrLighting = true;
		}
		g_pbrGLSL.resetUploadCache();
		if ( g_lightIndexDirty ) {
			g_lightIndexDirty = false;
			g_lightIndexTable.assign( m_lights.begin(), m_lights.end() ); // a std::set ordered by address
		}

		// global settings that are not set in renderstates
		gl().glFrontFace( GL_CW );
		gl().glCullFace( GL_BACK );
		gl().glPolygonOffset( -1, 1 );
		{
			const GLubyte pattern[132] = {
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55,
				0xAA, 0xAA, 0xAA, 0xAA, 0x55, 0x55, 0x55, 0x55
			};
			gl().glPolygonStipple( pattern );
		}
		gl().glEnableClientState( GL_VERTEX_ARRAY );
		g_vertexArray_enabled = true;
		gl().glColorMaterial( GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE );

		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );

		gl().glUseProgram( 0 );
		gl().glDisableVertexAttribArray( c_attr_TexCoord0 );
		gl().glDisableVertexAttribArray( c_attr_Tangent );
		gl().glDisableVertexAttribArray( c_attr_Binormal );

		if ( globalstate & RENDER_TEXTURE ) {
			gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT );
			gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT );
		}

		OpenGLState current;
		OpenGLState_constructDefault( current );
		current.m_sort = OpenGLState::eSortFirst;

		// default renderstate settings
		gl().glLineStipple( current.m_linestipple_factor, current.m_linestipple_pattern );
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_LINE );
		gl().glDisable( GL_LIGHTING );
		gl().glDisable( GL_TEXTURE_2D );
		gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
		g_texcoordArray_enabled = false;
		gl().glDisableClientState( GL_COLOR_ARRAY );
		g_colorArray_enabled = false;
		gl().glDisableClientState( GL_NORMAL_ARRAY );
		g_normalArray_enabled = false;
		gl().glDisable( GL_BLEND );
		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		gl().glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		gl().glDisable( GL_CULL_FACE );
		gl().glShadeModel( GL_FLAT );
		gl().glDisable( GL_DEPTH_TEST );
		gl().glDepthMask( GL_FALSE );
		gl().glDisable( GL_ALPHA_TEST );
		gl().glDisable( GL_LINE_STIPPLE );
		gl().glDisable( GL_POLYGON_STIPPLE );
		gl().glDisable( GL_POLYGON_OFFSET_LINE );

		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		gl().glColor4f( 1, 1, 1, 1 );
		gl().glDepthFunc( GL_LESS );
		gl().glAlphaFunc( GL_ALWAYS, 0 );
		gl().glLineWidth( 1 );
		gl().glPointSize( 1 );

		gl().glHint( GL_FOG_HINT, GL_NICEST );
		gl().glDisable( GL_FOG );
		setFogState( OpenGLFogState() );

		GlobalOpenGL_debugAssertNoErrors();

		debug_string( "begin rendering" );
		bool resolved = false;
		const auto resolve = [&](){
			resolved = true;
			OpenGLState reset = current;
			reset.m_program = nullptr; // unbind the program before the hook draws with its own
			OpenGLState_apply( reset, current, globalstate );
			g_resolveHook->resolve();
			gl().glActiveTexture( GL_TEXTURE0 );
			gl().glClientActiveTexture( GL_TEXTURE0 );
		};
		for ( auto& [ state, bucket ] : g_state_sorted )
		{
			// the HDR target is resolved once the scene passes are done, before highlights and overlays
			if ( g_resolveHook != 0 && !resolved && state.get().m_sort >= OpenGLState::eSortHighlight ) {
				resolve();
			}
			bucket->render( current, globalstate, viewer );
		}
		if ( g_resolveHook != 0 && !resolved ) {
			resolve();
		}
		debug_string( "end rendering" );

		OpenGLState reset = current; /* reset some states */
		reset.m_state = current.m_state & ~RENDER_TEXT; /* popmatrix after RENDER_TEXT */
		reset.m_program = nullptr; /* disable shader */
		OpenGLState_apply( reset, current, globalstate );
	}
	void realise() override {
		if ( --m_unrealised == 0 ) {
			if ( lightingEnabled() ) {
				g_bumpGLSL.create();
				g_depthFillGLSL.create();
				if ( ShaderCache_pbrGame() ) {
					ShaderCache_createLightingTables(); // before the light program, which reads g_ltcAvailable
					g_pbrGLSL.create();
					g_pbrBaseGLSL.create();
					g_shadowGLSL.create();
					g_tonemapGLSL.create();
					g_skyLitGLSL.create();
					ShaderCache_createWhiteTexture();
				}
			}

			g_skyboxGLSL.create();

			for ( auto& shader : m_shaders )
			{
				if ( !shader.value.empty() ) {
					shader.value->realise( shader.key );
				}
			}
		}
	}
	void unrealise() override {
		if ( ++m_unrealised == 1 ) {
			for ( auto& shader : m_shaders )
			{
				if ( !shader.value.empty() ) {
					shader.value->unrealise();
				}
			}
			if ( GlobalOpenGL().contextValid && lightingEnabled() ) {
				g_bumpGLSL.destroy();
				g_depthFillGLSL.destroy();
				if ( ShaderCache_pbrGame() ) {
					ShaderCache_releaseShadows();
					ShaderCache_releaseLightingTables();
					g_pbrGLSL.destroy();
					g_pbrBaseGLSL.destroy();
					g_shadowGLSL.destroy();
					g_tonemapGLSL.destroy();
					g_skyLitGLSL.destroy();
					gl().glDeleteTextures( 1, &g_pbrWhiteTexture );
					g_pbrWhiteTexture = 0;
				}
			}
			if( GlobalOpenGL().contextValid )
				g_skyboxGLSL.destroy();
		}
	}
	bool realised(){
		return m_unrealised == 0;
	}


	bool lightingEnabled() const {
		return m_lightingEnabled;
	}
	void extensionsInitialised(){
		setLightingEnabled( m_lightingEnabled );
	}
	void setLightingEnabled( bool enabled ){
		if ( m_lightingEnabled != enabled ) {
			unrealise();
			GlobalShaderSystem().setLightingEnabled( enabled );

			m_lightingEnabled = enabled;

			realise();
		}
	}

// light culling

	RendererLights m_lights;
	bool m_lightsChanged;
	typedef std::map<LightCullable*, LinearLightList> LightLists;
	LightLists m_lightLists;

	const LightList& attach( LightCullable& cullable ) override {
		return ( *m_lightLists.insert( LightLists::value_type( &cullable, LinearLightList( cullable, m_lights, EvaluateChangedCaller( *this ) ) ) ).first ).second;
	}
	void detach( LightCullable& cullable ) override {
		m_lightLists.erase( &cullable );
	}
	void changed( LightCullable& cullable ) override {
		LightLists::iterator i = m_lightLists.find( &cullable );
		ASSERT_MESSAGE( i != m_lightLists.end(), "cullable not attached" );
		( *i ).second.lightsChanged();
	}
	void attach( RendererLight& light ) override {
		const bool inserted = m_lights.insert( &light ).second;
		ASSERT_MESSAGE( inserted, "light could not be attached" );
		g_lightIndexDirty = true;
		changed( light );
	}
	void detach( RendererLight& light ) override {
		const bool erased = m_lights.erase( &light );
		ASSERT_MESSAGE( erased, "light could not be detached" );
		g_lightIndexDirty = true;
		changed( light );
	}
	void changed( RendererLight& light ) override {
		m_lightsChanged = true;
		g_shadowLightsDirty = true;
	}
	void evaluateChanged(){
		if ( m_lightsChanged ) {
			m_lightsChanged = false;
			for ( auto& [ cullable, lightList ] : m_lightLists )
			{
				lightList.lightsChanged();
			}
		}
	}
	typedef MemberCaller<OpenGLShaderCache, void(), &OpenGLShaderCache::evaluateChanged> EvaluateChangedCaller;

	typedef std::set<const Renderable*> Renderables;
	Renderables m_renderables;
	mutable bool m_traverseRenderablesMutex;

// renderables
	void attachRenderable( const Renderable& renderable ) override {
		ASSERT_MESSAGE( !m_traverseRenderablesMutex, "attaching renderable during traversal" );
		const bool inserted = m_renderables.insert( &renderable ).second;
		ASSERT_MESSAGE( inserted, "renderable could not be attached" );
	}
	void detachRenderable( const Renderable& renderable ) override {
		ASSERT_MESSAGE( !m_traverseRenderablesMutex, "detaching renderable during traversal" );
		const bool erased = m_renderables.erase( &renderable );
		ASSERT_MESSAGE( erased, "renderable could not be detached" );
	}
	void forEachRenderable( const RenderableCallback& callback ) const override {
		ASSERT_MESSAGE( !m_traverseRenderablesMutex, "for-each during traversal" );
		m_traverseRenderablesMutex = true;
		for ( const auto *rend : m_renderables )
		{
			callback( *rend );
		}
		m_traverseRenderablesMutex = false;
	}
};

void ShaderCache_setPBRPreview_impl( bool enabled ){
	// rebuilds every shader state and creates or destroys the PBR programs; the caller has left lighting mode
	// when turning the preview off, which already released the shadow atlases and programs
	g_ShaderCache->unrealise();
	g_pbrPreview = enabled;
	g_ShaderCache->realise();
}

void ShaderCache_extensionsInitialised(){
	g_ShaderCache->extensionsInitialised();
}

void ShaderCache_setBumpEnabled( bool enabled ){
	g_ShaderCache->setLightingEnabled( enabled );
}

// ============================================================================
// Shadow caster pass and shadow map generation.
// The scheme is ported from sh-renderer (draw_shadow_map.cpp, cascade.cpp, radiance.frag): back faces are
// culled and the bias is paid in the fragment program, rather than second-depth. See design.md in the
// stage2-shadow-mapping change for why, and the pbr gamepack README for the constants.
// ============================================================================

/// \brief The editor's caster rule (spec pbr-shadow-maps; the SH baker follows it).
/// Never occludes: sky (a low sky ceiling would otherwise block the sun everywhere), fog (a volume, not a
/// surface: its brush faces bound a region the light travels through, so treating them as occluders drops a hard
/// shadow of the volume), liquids, the surfaces that are not really there, and surfaceparm trans unless it is
/// also alphashadow. Alpha-tested materials cast through their preview alpha test in the caster draw.
inline bool Shadow_materialCasts( const IShader& material ){
	const int flags = material.getFlags();
	if ( ( flags & ( QER_SKY | QER_SURFSKY | QER_FOG | QER_LIQUID | QER_CLIP | QER_BOTCLIP | QER_AREAPORTAL | QER_NOSHADOWS ) ) != 0 ) {
		return false;
	}
	if ( ( flags & QER_SURFTRANS ) != 0 && ( flags & QER_ALPHASHADOW ) == 0 ) {
		return false;
	}
	// solid nodraw is caulk: it is the sunward face of most walls and ceilings, and with back faces culled the
	// drawn inner face cannot stand in for it. Non-solid nodraw (triggers, hints) is not there at all.
	return ( flags & QER_NODRAW ) == 0 || ( flags & QER_NONSOLID ) == 0;
}

/// \brief Collects the solid geometry inside one light's volume into a flat draw list.
/// Only the current material is tracked on the state stack; a depth pass has no use for the rest of the
/// OpenGLState, and highlighting and light lists are ignored outright.
class ShadowCasterRenderer : public Renderer
{
public:
	struct Caster
	{
		const OpenGLRenderable* m_renderable;
		const Matrix4* m_transform;
		IShader* m_material;
	};
private:
	std::vector<OpenGLShader*> m_state;
	std::vector<Caster> m_casters;
public:
	ShadowCasterRenderer(){
		m_state.push_back( 0 );
	}
	void PushState() override {
		m_state.push_back( m_state.back() );
	}
	void PopState() override {
		ASSERT_MESSAGE( !m_state.empty(), "popping empty shadow caster state stack" );
		m_state.pop_back();
	}
	void SetState( Shader* state, EStyle mode ) override {
		if ( mode == eFullMaterials ) {
			m_state.back() = static_cast<OpenGLShader*>( state );
		}
	}
	EStyle getStyle() const override {
		return eFullMaterials;
	}
	void Highlight( EHighlightMode mode, bool bEnable = true ) override {
	}
	void addRenderable( const OpenGLRenderable& renderable, const Matrix4& world ) override {
		OpenGLShader* shader = m_state.back();
		if ( shader == 0 || !shader->hasShader() ) {
			return; // a built-in state (clipper overlay, component handles), not scene geometry
		}
		IShader& material = shader->getShader();
		if ( !Shadow_materialCasts( material ) ) {
			return;
		}
		const Caster caster = { &renderable, &world, &material };
		m_casters.push_back( caster );
	}

	std::size_t size() const {
		return m_casters.size();
	}

	/// \brief Draws the collected geometry into whatever depth target is bound. The caster program must be enabled.
	void draw() const {
		const Matrix4* transform = 0;
		IShader::EAlphaFunc alphaFunc = IShader::eAlways;
		float alphaRef = 0;
		g_shadowGLSL.setAlphaTest( alphaFunc, alphaRef );

		// the caller's cull state is unknown here and tiles are drawn back to back, so put GL into the state the
		// tracking variable claims rather than assuming it; otherwise a tile whose first caster is double sided
		// takes no action and inherits the previous tile's enabled GL_CULL_FACE
		bool culling = false;
		gl().glDisable( GL_CULL_FACE );

		gl().glPushMatrix();

		for ( const Caster& caster : m_casters )
		{
			if ( transform == 0 || ( transform != caster.m_transform && !matrix4_affine_equal( *transform, *caster.m_transform ) ) ) {
				transform = caster.m_transform;
				gl().glPopMatrix();
				gl().glPushMatrix();
				gl().glMultMatrixf( reinterpret_cast<const float*>( transform ) );
				gl().glFrontFace( ( matrix4_handedness( *transform ) == MATRIX4_RIGHTHANDED ) ? GL_CW : GL_CCW );
			}

			// double sided materials have no back face to cull; everything else stores the surface nearest the light
			const bool doubleSided = caster.m_material->isDoubleSided()
			                      || ( ( caster.m_material->getFlags() & QER_CULL ) != 0 && caster.m_material->getCull() == IShader::eCullNone );
			if ( culling == doubleSided ) {
				culling = !doubleSided;
				if ( culling ) {
					gl().glEnable( GL_CULL_FACE );
					gl().glCullFace( GL_BACK );
				}
				else{
					gl().glDisable( GL_CULL_FACE );
				}
			}

			IShader::EAlphaFunc func;
			float ref;
			caster.m_material->getPreviewAlphaFunc( &func, &ref );
			if ( caster.m_material->getBaseColor() == 0 ) {
				func = IShader::eAlways;
			}
			if ( func != alphaFunc || ref != alphaRef ) {
				alphaFunc = func;
				alphaRef = ref;
				g_shadowGLSL.setAlphaTest( alphaFunc, alphaRef );
			}
			if ( alphaFunc != IShader::eAlways ) {
				gl().glBindTexture( GL_TEXTURE_2D, caster.m_material->getBaseColor()->texture_number );
			}

			caster.m_renderable->render( RENDER_FILL | RENDER_CULLFACE | RENDER_BUMP );
		}

		gl().glPopMatrix();
	}
};

GLuint g_sunShadowAtlas = 0;
GLuint g_spotShadowAtlas = 0;
GLuint g_sunShadowFBO = 0;
GLuint g_spotShadowFBO = 0;
bool g_spotShadowAtlasFullWarned = false;
/// \brief True while more spot lights want a tile than the atlas holds. Only then does which lights get one
/// depend on the camera, so only then must moving the camera re-run the spot pass.
bool g_spotShadowOversubscribed = false;
/// The camera the sun cascades were last fitted to; they follow the camera frustum, the spot tiles do not.
ShadowCascadeCamera g_lastCascadeCamera;
bool g_lastCascadeCameraValid = false;

inline QOpenGLExtraFunctions& glExtra(){
	return *QOpenGLContext::currentContext()->extraFunctions();
}

void Shadow_sceneChanged(){
	g_shadowGeometryDirty = true;
}

/// \brief One depth texture with hardware comparison, plus an FBO that renders into it.
bool Shadow_createAtlas( GLuint& texture, GLuint& fbo ){
	QOpenGLExtraFunctions& ef = glExtra();

	gl().glActiveTexture( GL_TEXTURE0 );
	gl().glGenTextures( 1, &texture );
	gl().glBindTexture( GL_TEXTURE_2D, texture );
	gl().glTexImage2D( GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, GLsizei( c_shadowAtlasSize ), GLsizei( c_shadowAtlasSize ),
	                   0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, 0 );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	// GL_LINEAR on a comparison texture gives a free 2x2 hardware PCF under each of the nine taps
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE );
	gl().glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL );
	gl().glBindTexture( GL_TEXTURE_2D, 0 );

	GLint previousFBO = 0;
	gl().glGetIntegerv( GL_FRAMEBUFFER_BINDING, &previousFBO );

	ef.glGenFramebuffers( 1, &fbo );
	ef.glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	ef.glFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, texture, 0 );
	gl().glDrawBuffer( GL_NONE );
	gl().glReadBuffer( GL_NONE );
	const GLenum status = ef.glCheckFramebufferStatus( GL_FRAMEBUFFER );
	ef.glBindFramebuffer( GL_FRAMEBUFFER, GLuint( previousFBO ) );

	while ( gl().glGetError() != GL_NO_ERROR ) {} // the framebuffer status is the verdict, not the error queue

	if ( status != GL_FRAMEBUFFER_COMPLETE ) {
		ef.glDeleteFramebuffers( 1, &fbo );
		fbo = 0;
		gl().glDeleteTextures( 1, &texture );
		texture = 0;
		return false;
	}
	return true;
}

void ShaderCache_releaseShadows(){
	g_count_shadowRegions = 0; // no shadow update this frame (also called each frame lighting mode runs without shadows)
	if ( g_sunShadowFBO != 0 || g_spotShadowFBO != 0 ) {
		QOpenGLExtraFunctions& ef = glExtra();
		if ( g_sunShadowFBO != 0 ) {
			ef.glDeleteFramebuffers( 1, &g_sunShadowFBO );
			g_sunShadowFBO = 0;
		}
		if ( g_spotShadowFBO != 0 ) {
			ef.glDeleteFramebuffers( 1, &g_spotShadowFBO );
			g_spotShadowFBO = 0;
		}
	}
	if ( g_sunShadowAtlas != 0 ) {
		gl().glDeleteTextures( 1, &g_sunShadowAtlas );
		g_sunShadowAtlas = 0;
	}
	if ( g_spotShadowAtlas != 0 ) {
		gl().glDeleteTextures( 1, &g_spotShadowAtlas );
		g_spotShadowAtlas = 0;
	}
	g_shadowAssignments.clear();
	g_lastCascadeCameraValid = false;
	g_shadowGeometryDirty = true;
	g_shadowLightsDirty = true;
}

/// \brief Creates the atlases on first use in lighting mode. Any failure disables shadows for the session.
bool Shadow_ensureAtlases(){
	if ( !g_shadowsAvailable ) {
		return false;
	}

	// the shader cache module does not depend on the scene graph, so this cannot be done in ShaderCache_Construct
	static bool s_sceneObserved = false;
	if ( !s_sceneObserved ) {
		s_sceneObserved = true;
		GlobalSceneGraph().addSceneChangedCallback( FreeCaller<void(), Shadow_sceneChanged>() );
	}

	if ( g_sunShadowAtlas != 0 && g_spotShadowAtlas != 0 ) {
		return true;
	}

	const char* reason = 0;

	GLint units = 0;
	gl().glGetIntegerv( GL_MAX_TEXTURE_IMAGE_UNITS, &units );
	if ( units < c_shadowTextureUnits ) {
		reason = "fewer than seven texture image units";
	}
	else if ( !g_shadowGLSL.created() ) {
		reason = "the shadow caster program is unavailable";
	}
	else if ( !Shadow_createAtlas( g_sunShadowAtlas, g_sunShadowFBO )
	       || !Shadow_createAtlas( g_spotShadowAtlas, g_spotShadowFBO ) ) {
		reason = "depth texture framebuffers are unavailable";
	}

	if ( reason != 0 ) {
		ShaderCache_releaseShadows();
		g_shadowsAvailable = false;
		globalWarningStream() << "Lighting mode: " << reason << ", rendering without shadows\n";
		return false;
	}
	return true;
}

/// \brief Renders one tile of an atlas: collects the casters visible from \p projection and \p view, then draws
/// them depth-only into the tile, inset by one texel so a PCF tap cannot reach a neighbouring tile.
void Shadow_renderTile( const Matrix4& projection, const Matrix4& view, GLint x, GLint y, GLsizei size ){
	View volume( true );
	volume.Construct( projection, view, std::size_t( size ), std::size_t( size ) );

	ShadowCasterRenderer casters;
	Scene_RenderShadowCasters( casters, volume );

	gl().glViewport( x + 1, y + 1, size - 2, size - 2 );
	gl().glScissor( x + 1, y + 1, size - 2, size - 2 );

	gl().glMatrixMode( GL_PROJECTION );
	gl().glLoadMatrixf( reinterpret_cast<const float*>( &projection ) );
	gl().glMatrixMode( GL_MODELVIEW );
	gl().glLoadMatrixf( reinterpret_cast<const float*>( &view ) );

	casters.draw();
}

/// \brief The atlas region a tile occupies, as the uv scale and offset the fragment program applies.
inline Vector4 Shadow_tileUV( GLint x, GLint y, GLsizei size ){
	const float atlas = float( c_shadowAtlasSize );
	return Vector4( float( size - 2 ) / atlas, float( size - 2 ) / atlas, float( x + 1 ) / atlas, float( y + 1 ) / atlas );
}

void Shadow_generateSun( const ShadowCascadeCamera& camera, const RendererLight& light ){
	ShadowCascades cascades;
	ShadowCascades_compute( cascades, camera, light.params().direction );

	glExtra().glBindFramebuffer( GL_FRAMEBUFFER, g_sunShadowFBO );
	gl().glViewport( 0, 0, GLsizei( c_shadowAtlasSize ), GLsizei( c_shadowAtlasSize ) );
	gl().glScissor( 0, 0, GLsizei( c_shadowAtlasSize ), GLsizei( c_shadowAtlasSize ) );
	gl().glClear( GL_DEPTH_BUFFER_BIT );

	ShadowAssignment& assignment = g_shadowAssignments[ &light ];
	assignment.sun = true;
	assignment.cascades = c_shadowCascadeCount;

	// three 1024 cascades in a 2x2 grid; the fourth quadrant is unused
	for ( std::size_t i = 0; i < c_shadowCascadeCount; ++i )
	{
		const GLsizei size = GLsizei( c_shadowCascadeSize );
		const GLint x = GLint( ( i % 2 ) * c_shadowCascadeSize );
		const GLint y = GLint( ( i / 2 ) * c_shadowCascadeSize );

		Shadow_renderTile( cascades.projection[i], cascades.view, x, y, size );
		++g_count_shadowRegions;

		assignment.worldToShadow[i] = cascades.viewProjection[i];
		assignment.uvScaleOffset[i] = Shadow_tileUV( x, y, size );
		assignment.splits[i] = cascades.splits[i];
	}
}

void Shadow_generateSpot( const RendererLight& light, std::size_t tile ){
	const RendererLightParams& params = light.params();

	// an area light's frustum is aligned with its rectangle (and with the pyramid its gizmo draws); a spot's cone
	// is round, so any roll about its axis covers it
	const Matrix4 view = params.type == RendererLightParams::eArea
	                     ? matrix4_light_view( params.direction, params.origin, params.up )
	                     : matrix4_light_view( params.direction, params.origin );

	// a frustum covering twice the outer cone half-angle; an area light's cosOuter is cos(_frustum), clamped like halfAngle below
	const float cosOuter = std::min( std::max( params.cosOuter, -1.f ), 1.f );
	const float halfAngle = std::min( float( acos( cosOuter ) ), float( c_half_pi ) - 0.02f );
	const float extent = c_spotShadowNear * std::tan( halfAngle );
	const float farPlane = std::max( params.radius, c_spotShadowNear + 1.f );
	const Matrix4 projection = matrix4_frustum( -extent, extent, -extent, extent, c_spotShadowNear, farPlane );

	const GLsizei size = GLsizei( c_spotShadowTileSize );
	const GLint x = GLint( ( tile % c_spotShadowTilesPerRow ) * c_spotShadowTileSize );
	const GLint y = GLint( ( tile / c_spotShadowTilesPerRow ) * c_spotShadowTileSize );

	Shadow_renderTile( projection, view, x, y, size );
	++g_count_shadowRegions;

	ShadowAssignment& assignment = g_shadowAssignments[ &light ];
	assignment.sun = false;
	assignment.cascades = 1;
	assignment.worldToShadow[0] = matrix4_multiplied_by_matrix4( projection, view );
	assignment.uvScaleOffset[0] = Shadow_tileUV( x, y, size );
}

/// \brief Orders casting spot and area lights by distance from the camera, so the ones that matter get the tiles.
/// Equal distances are ordered by address, so the ranking, and the set of tile winners, is stable while the camera is still.
struct SpotByDistance
{
	Vector3 m_viewer;
	explicit SpotByDistance( const Vector3& viewer ) : m_viewer( viewer ){
	}
	bool operator()( const RendererLight* a, const RendererLight* b ) const {
		const float da = vector3_length_squared( a->params().origin - m_viewer );
		const float db = vector3_length_squared( b->params().origin - m_viewer );
		return da < db || ( da == db && std::less<const RendererLight*>()( a, b ) );
	}
};

/// \brief The casting lights the shadow pass serves: the first casting light_sun (LightInstance reports every other
/// sun as non-casting, because only the first in map order lights anything), and every casting spot and area light.
/// Shared by Shadow_generate and the refit test in ShaderCache_updateShadows, so the two cannot disagree.
void Shadow_castingLights( const RendererLight*& sunLight, std::vector<const RendererLight*>& spotLights ) {
	sunLight = 0;
	spotLights.clear();
	for ( const RendererLight* light : g_ShaderCache->m_lights ) {
		const RendererLightParams& params = light->params();
		if ( !params.castsShadows ) {
			continue;
		}
		if ( params.type == RendererLightParams::eSun ) {
			if ( sunLight == 0 ) {
				sunLight = light;
			}
		}
		else if ( params.type == RendererLightParams::eSpot || params.type == RendererLightParams::eArea ) {
			// area lights with _frustum > 0 share the spot atlas and its nearest-to-camera assignment
			spotLights.push_back( light );
		}
	}
}

/// \brief While more casting spot and area lights exist than the atlas holds: the lights holding a tile, in address
/// order. Replaced by every spot refit and empty when the atlas is not oversubscribed (lighting-preview-perf D5).
std::vector<const RendererLight*> g_spotShadowWinners;

/// \brief Sorts \p spotLights nearest to \p viewer first and returns, in address order, the ones that get a tile.
std::vector<const RendererLight*> Shadow_rankSpots( std::vector<const RendererLight*>& spotLights, const Vector3& viewer ) {
	std::sort( spotLights.begin(), spotLights.end(), SpotByDistance( viewer ) );
	std::vector<const RendererLight*> winners( spotLights.begin(), spotLights.begin() + std::min( spotLights.size(), c_spotShadowTileCount ) );
	std::sort( winners.begin(), winners.end(), std::less<const RendererLight*>() );
	return winners;
}

/// \brief Sets up the depth-only state shared by every tile, renders what is stale, and restores the target.
void Shadow_generate( const ShadowCascadeCamera& camera, bool sun, bool spots ){
	QOpenGLExtraFunctions& ef = glExtra();

	GLint previousFBO = 0;
	gl().glGetIntegerv( GL_FRAMEBUFFER_BINDING, &previousFBO );
	GLint previousViewport[4];
	gl().glGetIntegerv( GL_VIEWPORT, previousViewport );

	gl().glColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
	gl().glDepthMask( GL_TRUE );
	gl().glEnable( GL_DEPTH_TEST );
	gl().glDepthFunc( GL_LEQUAL );
	gl().glDisable( GL_BLEND );
	gl().glDisable( GL_ALPHA_TEST );
	gl().glDisable( GL_LIGHTING );
	gl().glDisable( GL_FOG );
	gl().glDisable( GL_POLYGON_STIPPLE );
	gl().glDisable( GL_LINE_STIPPLE );
	gl().glDisable( GL_POLYGON_OFFSET_FILL );
	gl().glDisable( GL_POLYGON_OFFSET_LINE );
	gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
	gl().glEnable( GL_SCISSOR_TEST );

	gl().glActiveTexture( GL_TEXTURE0 );
	gl().glClientActiveTexture( GL_TEXTURE0 );
	gl().glEnableClientState( GL_VERTEX_ARRAY );
	gl().glDisableClientState( GL_NORMAL_ARRAY );
	gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );
	gl().glDisableClientState( GL_COLOR_ARRAY );

	g_shadowGLSL.enable();

	// the table is rebuilt rather than patched: the light pointers it is keyed on are only valid while nothing
	// changes, and anything that could invalidate one also marks the spot tiles stale
	if ( spots ) {
		g_shadowAssignments.clear();
	}
	else
	{
		for ( ShadowAssignments::iterator i = g_shadowAssignments.begin(); i != g_shadowAssignments.end(); )
		{
			i = ( *i ).second.sun ? g_shadowAssignments.erase( i ) : ++i;
		}
	}

	const RendererLight* sunLight;
	std::vector<const RendererLight*> spotLights;
	Shadow_castingLights( sunLight, spotLights );

	if ( sun && sunLight != 0 ) {
		Shadow_generateSun( camera, *sunLight );
	}

	if ( spots ) {
		g_spotShadowOversubscribed = spotLights.size() > c_spotShadowTileCount;
		// every spot refit replaces the stored winners, so a light re-created at a freed address is never taken for one
		// that already holds a tile; both also set g_shadowLightsDirty, which makes the refit stale
		std::vector<const RendererLight*> winners = Shadow_rankSpots( spotLights, camera.origin );
		if ( g_spotShadowOversubscribed ) {
			g_spotShadowWinners.swap( winners );
		}
		else {
			g_spotShadowWinners.clear();
		}
	}

	if ( spots && !spotLights.empty() ) {

		ef.glBindFramebuffer( GL_FRAMEBUFFER, g_spotShadowFBO );
		gl().glViewport( 0, 0, GLsizei( c_shadowAtlasSize ), GLsizei( c_shadowAtlasSize ) );
		gl().glScissor( 0, 0, GLsizei( c_shadowAtlasSize ), GLsizei( c_shadowAtlasSize ) );
		gl().glClear( GL_DEPTH_BUFFER_BIT );

		const std::size_t count = std::min( spotLights.size(), c_spotShadowTileCount );
		for ( std::size_t i = 0; i < count; ++i )
		{
			Shadow_generateSpot( *spotLights[i], i );
		}

		if ( spotLights.size() > c_spotShadowTileCount && !g_spotShadowAtlasFullWarned ) {
			g_spotShadowAtlasFullWarned = true;
			globalWarningStream() << "Lighting mode: more than " << c_spotShadowTileCount
			                      << " shadow casting spot and area lights; the " << ( spotLights.size() - c_spotShadowTileCount )
			                      << " furthest from the camera render unshadowed\n";
		}
	}

	g_shadowGLSL.disable();

	gl().glDisable( GL_SCISSOR_TEST );
	gl().glDisable( GL_CULL_FACE );
	gl().glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	gl().glBindTexture( GL_TEXTURE_2D, 0 );

	ef.glBindFramebuffer( GL_FRAMEBUFFER, GLuint( previousFBO ) );
	gl().glViewport( previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3] );

	g_vertexArray_enabled = true;
	g_normalArray_enabled = false;
	g_texcoordArray_enabled = false;
	g_colorArray_enabled = false;

	GlobalOpenGL_debugAssertNoErrors();
}

/// \brief True when the cascades would be fitted to a different frustum than the one they were last fitted to.
inline bool Shadow_cameraMoved( const ShadowCascadeCamera& camera ){
	if ( !g_lastCascadeCameraValid ) {
		return true;
	}
	const ShadowCascadeCamera& last = g_lastCascadeCamera;
	return !vector3_equal_epsilon( last.origin, camera.origin, 1e-3f )
	    || !vector3_equal_epsilon( last.forward, camera.forward, 1e-5f )
	    || !vector3_equal_epsilon( last.right, camera.right, 1e-5f )
	    || !vector3_equal_epsilon( last.up, camera.up, 1e-5f )
	    || last.halfWidthAtNear != camera.halfWidthAtNear
	    || last.halfHeightAtNear != camera.halfHeightAtNear
	    || last.nearDistance != camera.nearDistance
	    || last.farDistance != camera.farDistance;
}

void ShaderCache_updateShadows( const ShadowCascadeCamera& camera, const Matrix4& cameraView ){
	g_count_shadowRegions = 0;
	if ( !ShaderCache_pbrGame() || !g_ShaderCache->lightingEnabled() || !Shadow_ensureAtlases() ) {
		return;
	}

	g_shadowCameraView = cameraView;

	// editing the scene or any light invalidates both atlases; moving the camera refits the cascades, which are
	// fitted to the camera frustum. Spot tiles are camera independent while every casting spot gets one. Once the atlas
	// is oversubscribed the winners are "the nearest to the camera", so a move re-renders the spots only when it
	// changes that set, which depends on the camera's position alone: rotating never does (lighting-preview-perf D5).
	const bool moved = Shadow_cameraMoved( camera );
	const bool stale = g_shadowGeometryDirty || g_shadowLightsDirty;
	const bool refitSun = stale || moved;
	bool refitSpots = stale;
	if ( !stale && moved && g_spotShadowOversubscribed ) {
		const RendererLight* sunLight;
		std::vector<const RendererLight*> spotLights;
		Shadow_castingLights( sunLight, spotLights );
		refitSpots = Shadow_rankSpots( spotLights, camera.origin ) != g_spotShadowWinners;
	}
	if ( refitSun || refitSpots ) {
		// cleared before the traversal, not after: generating walks the scene graph and can itself signal a
		// change, and clearing afterwards would swallow it and leave the atlases stale until the next edit
		g_shadowGeometryDirty = false;
		g_shadowLightsDirty = false;
		g_lastCascadeCamera = camera;
		g_lastCascadeCameraValid = true;
		Shadow_generate( camera, refitSun, refitSpots );
	}

	// units 5 and 6 sit above the five a PBR material binds, and no other pass touches them
	gl().glActiveTexture( GL_TEXTURE5 );
	gl().glBindTexture( GL_TEXTURE_2D, g_sunShadowAtlas );
	gl().glActiveTexture( GL_TEXTURE6 );
	gl().glBindTexture( GL_TEXTURE_2D, g_spotShadowAtlas );
	gl().glActiveTexture( GL_TEXTURE0 );
	gl().glClientActiveTexture( GL_TEXTURE0 );
}


/// \brief Binds the LTC tables on their unit for the frame. Called from Cam_Draw in PBR lighting mode, whatever the
/// shadow preference; no pass's state touches unit 7, so the binding holds for the frame.
void ShaderCache_bindLightingTables(){
	if ( !ShaderCache_pbrGame() || !g_ShaderCache->lightingEnabled() ) {
		return;
	}
	gl().glActiveTexture( GL_TEXTURE0 + c_ltcTextureUnit );
	gl().glBindTexture( GL_TEXTURE_2D, g_ltcTexture );
	gl().glActiveTexture( GL_TEXTURE0 );
	gl().glClientActiveTexture( GL_TEXTURE0 );
}

Vector3 g_DebugShaderColours[256];
Shader* g_defaultPointLight = 0;

void ShaderCache_Construct(){
	g_ShaderCache = new OpenGLShaderCache;
	GlobalTexturesCache().attach( *g_ShaderCache );
	GlobalShaderSystem().attach( *g_ShaderCache );

	if ( g_pGameDescription->mGameType == "doom3" ) {
		g_defaultPointLight = g_ShaderCache->capture( "lights/defaultPointLight" );
		//Shader* overbright =
		g_ShaderCache->capture( "$OVERBRIGHT" );

#if LIGHT_SHADER_DEBUG
		for ( std::size_t i = 0; i < 256; ++i )
		{
			g_DebugShaderColours[i] = Vector3( i / 256.0, i / 256.0, i / 256.0 );
		}

		g_DebugShaderColours[0] = Vector3( 1, 0, 0 );
		g_DebugShaderColours[1] = Vector3( 1, 0.5, 0 );
		g_DebugShaderColours[2] = Vector3( 1, 1, 0 );
		g_DebugShaderColours[3] = Vector3( 0.5, 1, 0 );
		g_DebugShaderColours[4] = Vector3( 0, 1, 0 );
		g_DebugShaderColours[5] = Vector3( 0, 1, 0.5 );
		g_DebugShaderColours[6] = Vector3( 0, 1, 1 );
		g_DebugShaderColours[7] = Vector3( 0, 0.5, 1 );
		g_DebugShaderColours[8] = Vector3( 0, 0, 1 );
		g_DebugShaderColours[9] = Vector3( 0.5, 0, 1 );
		g_DebugShaderColours[10] = Vector3( 1, 0, 1 );
		g_DebugShaderColours[11] = Vector3( 1, 0, 0.5 );

		g_lightDebugShaders.reserve( 256 );
		StringOutputStream buffer( 256 );
		for ( std::size_t i = 0; i < 256; ++i )
		{
			g_lightDebugShaders.push_back( g_ShaderCache->capture( buffer( '(', g_DebugShaderColours[i].x(), ' ', g_DebugShaderColours[i].y(), ' ', g_DebugShaderColours[i].z(), ')' ) ) );
		}
#endif
	}
}

void ShaderCache_Destroy(){
	if ( g_pGameDescription->mGameType == "doom3" ) {
		g_ShaderCache->release( "lights/defaultPointLight" );
		g_ShaderCache->release( "$OVERBRIGHT" );
		g_defaultPointLight = 0;

#if LIGHT_SHADER_DEBUG
		g_lightDebugShaders.clear();
		StringOutputStream buffer( 256 );
		for ( std::size_t i = 0; i < 256; ++i )
		{
			g_ShaderCache->release( buffer( '(', g_DebugShaderColours[i].x(), ' ', g_DebugShaderColours[i].y(), ' ', g_DebugShaderColours[i].z(), ')' ) );
		}
#endif
	}

	GlobalShaderSystem().detach( *g_ShaderCache );
	GlobalTexturesCache().detach( *g_ShaderCache );
	delete g_ShaderCache;
}

ShaderCache* GetShaderCache(){
	return g_ShaderCache;
}

inline void setTextureState( GLint& current, const GLint& texture, GLenum textureUnit ){
	if ( texture != current ) {
		gl().glActiveTexture( textureUnit );
		gl().glClientActiveTexture( textureUnit );
		gl().glBindTexture( GL_TEXTURE_2D, texture );
		GlobalOpenGL_debugAssertNoErrors();
		current = texture;
	}
}

inline void setTextureState( GLint& current, const GLint& texture ){
	if ( texture != current ) {
		gl().glBindTexture( GL_TEXTURE_2D, texture );
		GlobalOpenGL_debugAssertNoErrors();
		current = texture;
	}
}

inline void setState( unsigned int state, unsigned int delta, unsigned int flag, GLenum glflag ){
	if ( delta & state & flag ) {
		gl().glEnable( glflag );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & flag ) {
		gl().glDisable( glflag );
		GlobalOpenGL_debugAssertNoErrors();
	}
}

void OpenGLState_apply( const OpenGLState& self, OpenGLState& current, unsigned int globalstate ){
	debug_int( "sort", int( self.m_sort ) );
	debug_int( "texture", self.m_texture );
	debug_int( "state", self.m_state );
	debug_int( "address", int( std::size_t( &self ) ) );

	count_state();

	if ( self.m_state & RENDER_OVERRIDE ) {
		globalstate |= RENDER_FILL;
	}
	if ( self.m_state & RENDER_TEXT ) {
		globalstate |= RENDER_TEXTURE | RENDER_BLEND | RENDER_FILL | RENDER_TEXT;
	}

	const unsigned int state = self.m_state & globalstate;
	const unsigned int delta = state ^ current.m_state;

	GlobalOpenGL_debugAssertNoErrors();

	if ( delta & state & RENDER_TEXT ) {
		gl().glMatrixMode( GL_PROJECTION );
		gl().glPushMatrix();
		gl().glLoadIdentity();
		GLint viewprt[4];
		gl().glGetIntegerv( GL_VIEWPORT, viewprt );
		//globalOutputStream() << viewprt[2] << ' ' << viewprt[3] << '\n';
		gl().glOrtho( 0, viewprt[2], 0, viewprt[3], -100, 100 );
		gl().glTranslated( double( viewprt[2] ) / 2.0, double( viewprt[3] ) / 2.0, 0 );
		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPushMatrix();
		gl().glLoadIdentity();

		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_TEXT ) {
		gl().glMatrixMode( GL_PROJECTION );
		gl().glPopMatrix();
		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPopMatrix();

		GlobalOpenGL_debugAssertNoErrors();
	}

	GLProgram* program = ( state & RENDER_PROGRAM ) != 0 ? self.m_program : 0;

	if ( program != current.m_program ) {
		if ( current.m_program != 0 ) {
			current.m_program->disable();
//why?			gl().glColor4fv( vector4_to_array( current.m_colour ) );
			debug_colour( "cleaning program" );
		}

		current.m_program = program;

		if ( current.m_program != 0 ) {
			current.m_program->enable();
		}
	}

	if ( delta & state & RENDER_FILL ) {
		//qglPolygonMode ( GL_BACK, GL_LINE );
		//qglPolygonMode ( GL_FRONT, GL_FILL );
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_FILL );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_FILL ) {
		gl().glPolygonMode( GL_FRONT_AND_BACK, GL_LINE );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_OFFSETLINE, GL_POLYGON_OFFSET_LINE );

	if ( delta & state & RENDER_LIGHTING ) {
		gl().glEnable( GL_LIGHTING );
		gl().glEnable( GL_COLOR_MATERIAL );
		gl().glEnable( GL_RESCALE_NORMAL );
		gl().glEnableClientState( GL_NORMAL_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		g_normalArray_enabled = true;
	}
	else if ( delta & ~state & RENDER_LIGHTING ) {
		gl().glDisable( GL_LIGHTING );
		gl().glDisable( GL_COLOR_MATERIAL );
		gl().glDisable( GL_RESCALE_NORMAL );
		gl().glDisableClientState( GL_NORMAL_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		g_normalArray_enabled = false;
	}

	if ( delta & state & RENDER_TEXTURE ) {
		GlobalOpenGL_debugAssertNoErrors();

		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );

		gl().glEnable( GL_TEXTURE_2D );

		gl().glColor4f( 1, 1, 1, self.m_colour[3] );
		debug_colour( "setting texture" );

		gl().glEnableClientState( GL_TEXTURE_COORD_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		g_texcoordArray_enabled = true;
	}
	else if ( delta & ~state & RENDER_TEXTURE ) {
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );

		gl().glDisable( GL_TEXTURE_2D );
		gl().glBindTexture( GL_TEXTURE_2D, 0 );
		current.m_texture = 0; // keep the cache in step with the unbind, or the next state with the same texture skips its bind
		gl().glDisableClientState( GL_TEXTURE_COORD_ARRAY );

		GlobalOpenGL_debugAssertNoErrors();
		g_texcoordArray_enabled = false;
	}

	if ( delta & state & RENDER_BLEND ) {
// FIXME: some .TGA are buggy, have a completely empty alpha channel
// if such brushes are rendered in this loop they would be totally transparent with GL_MODULATE
// so I decided using GL_DECAL instead
// if an empty-alpha-channel or nearly-empty texture is used. It will be blank-transparent.
// this could get better if you can get glTexEnviv (GL_TEXTURE_ENV, to work .. patches are welcome

		gl().glEnable( GL_BLEND );
		gl().glActiveTexture( GL_TEXTURE0 );
//		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL );
//		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE ); //uses actual alpha channel, = invis, if qer_trans + empty alpha channel
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_BLEND ) {
		gl().glDisable( GL_BLEND );
		gl().glActiveTexture( GL_TEXTURE0 );
//		gl().glTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_CULLFACE, GL_CULL_FACE );

	if ( delta & state & RENDER_SMOOTH ) {
		gl().glShadeModel( GL_SMOOTH );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_SMOOTH ) {
		gl().glShadeModel( GL_FLAT );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_SCALED, GL_NORMALIZE ); // not GL_RESCALE_NORMAL

	setState( state, delta, RENDER_DEPTHTEST, GL_DEPTH_TEST );

	if ( delta & state & RENDER_DEPTHWRITE ) {
		gl().glDepthMask( GL_TRUE );

#if DEBUG_RENDER
		GLboolean depthEnabled;
		gl().glGetBooleanv( GL_DEPTH_WRITEMASK, &depthEnabled );
		ASSERT_MESSAGE( depthEnabled, "failed to set depth buffer mask bit" );
#endif
		debug_string( "enabled depth-buffer writing" );

		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_DEPTHWRITE ) {
		gl().glDepthMask( GL_FALSE );

#if DEBUG_RENDER
		GLboolean depthEnabled;
		gl().glGetBooleanv( GL_DEPTH_WRITEMASK, &depthEnabled );
		ASSERT_MESSAGE( !depthEnabled, "failed to set depth buffer mask bit" );
#endif
		debug_string( "disabled depth-buffer writing" );

		GlobalOpenGL_debugAssertNoErrors();
	}

	if ( delta & state & RENDER_COLOURWRITE ) {
		gl().glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		GlobalOpenGL_debugAssertNoErrors();
	}
	else if ( delta & ~state & RENDER_COLOURWRITE ) {
		gl().glColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_ALPHATEST, GL_ALPHA_TEST );

	if ( delta & state & RENDER_COLOURARRAY ) {
		gl().glEnableClientState( GL_COLOR_ARRAY );
		GlobalOpenGL_debugAssertNoErrors();
		debug_colour( "enabling color_array" );
		g_colorArray_enabled = true;
	}
	else if ( delta & ~state & RENDER_COLOURARRAY ) {
		gl().glDisableClientState( GL_COLOR_ARRAY );
		gl().glColor4fv( vector4_to_array( self.m_colour ) );
		debug_colour( "cleaning color_array" );
		GlobalOpenGL_debugAssertNoErrors();
		g_colorArray_enabled = false;
	}

	if ( delta & ~state & RENDER_COLOURCHANGE ) {
		gl().glColor4fv( vector4_to_array( self.m_colour ) );
		GlobalOpenGL_debugAssertNoErrors();
	}

	setState( state, delta, RENDER_LINESTIPPLE, GL_LINE_STIPPLE );

	setState( state, delta, RENDER_POLYGONSTIPPLE, GL_POLYGON_STIPPLE );

	setState( state, delta, RENDER_FOG, GL_FOG );

	if ( ( state & RENDER_FOG ) != 0 ) {
		setFogState( self.m_fog );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_fog = self.m_fog;
	}

	if ( state & RENDER_DEPTHTEST && self.m_depthfunc != current.m_depthfunc ) {
		gl().glDepthFunc( self.m_depthfunc );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_depthfunc = self.m_depthfunc;
	}

	if ( state & RENDER_LINESTIPPLE
	     && ( self.m_linestipple_factor != current.m_linestipple_factor
	          || self.m_linestipple_pattern != current.m_linestipple_pattern ) ) {
		gl().glLineStipple( self.m_linestipple_factor, self.m_linestipple_pattern );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_linestipple_factor = self.m_linestipple_factor;
		current.m_linestipple_pattern = self.m_linestipple_pattern;
	}


	if ( state & RENDER_ALPHATEST
	     && ( self.m_alphafunc != current.m_alphafunc
	          || self.m_alpharef != current.m_alpharef ) ) {
		gl().glAlphaFunc( self.m_alphafunc, self.m_alpharef );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_alphafunc = self.m_alphafunc;
		current.m_alpharef = self.m_alpharef;
	}

	{
		GLint texture0 = 0;
		GLint texture1 = 0;
		GLint texture2 = 0;
		GLint texture3 = 0;
		GLint texture4 = 0;
		GLint texture5 = 0;
		GLint texture6 = 0;
		GLint texture7 = 0;
		//if( state & RENDER_TEXTURE ) != 0)
		{
			texture0 = self.m_texture;
			texture1 = self.m_texture1;
			texture2 = self.m_texture2;
			texture3 = self.m_texture3;
			texture4 = self.m_texture4;
			texture5 = self.m_texture5;
			texture6 = self.m_texture6;
			texture7 = self.m_texture7;
		}

		{
			setTextureState( current.m_texture, texture0, GL_TEXTURE0 );
			setTextureState( current.m_texture1, texture1, GL_TEXTURE1 );
			setTextureState( current.m_texture2, texture2, GL_TEXTURE2 );
			setTextureState( current.m_texture3, texture3, GL_TEXTURE3 );
			setTextureState( current.m_texture4, texture4, GL_TEXTURE4 );
			setTextureState( current.m_texture5, texture5, GL_TEXTURE5 );
			setTextureState( current.m_texture6, texture6, GL_TEXTURE6 );
			setTextureState( current.m_texture7, texture7, GL_TEXTURE7 );
			// leave unit 0 active: fixed-function texcoord pointers set by renderables must land on unit 0
			// even when a pass binds textures on higher units (PBR passes bind five)
			gl().glActiveTexture( GL_TEXTURE0 );
			gl().glClientActiveTexture( GL_TEXTURE0 );
		}
	}


	if( current.m_textureSkyBox != self.m_textureSkyBox ){
		gl().glActiveTexture( GL_TEXTURE0 );
		gl().glClientActiveTexture( GL_TEXTURE0 );
		gl().glBindTexture( GL_TEXTURE_CUBE_MAP, self.m_textureSkyBox );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_textureSkyBox = self.m_textureSkyBox;
	}

	if ( state & RENDER_TEXTURE && self.m_colour[3] != current.m_colour[3] ) {
		debug_colour( "setting alpha" );
		gl().glColor4f( 1, 1, 1, self.m_colour[3] );
		GlobalOpenGL_debugAssertNoErrors();
	}

	if ( !( state & RENDER_TEXTURE )
	     && self.m_colour != current.m_colour ) {
		gl().glColor4fv( vector4_to_array( self.m_colour ) );
		debug_colour( "setting non-texture" );
		GlobalOpenGL_debugAssertNoErrors();
	}
	current.m_colour = self.m_colour;

	if ( state & RENDER_BLEND
	     && ( self.m_blend_src != current.m_blend_src || self.m_blend_dst != current.m_blend_dst ) ) {
		gl().glBlendFunc( self.m_blend_src, self.m_blend_dst );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_blend_src = self.m_blend_src;
		current.m_blend_dst = self.m_blend_dst;
	}

	if ( !( state & RENDER_FILL )
	     && self.m_linewidth != current.m_linewidth ) {
		gl().glLineWidth( self.m_linewidth );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_linewidth = self.m_linewidth;
	}

	if ( !( state & RENDER_FILL )
	     && self.m_pointsize != current.m_pointsize ) {
		gl().glPointSize( self.m_pointsize );
		GlobalOpenGL_debugAssertNoErrors();
		current.m_pointsize = self.m_pointsize;
	}

	current.m_state = state;

	GlobalOpenGL_debugAssertNoErrors();
}

/// \brief Orders a light-major state's entries by light (lighting-preview-perf D1): fills \p order with the entry
/// indices, grouped by the light's index in g_lightIndexTable and in collection order within a light (a stable counting
/// sort, O(n)). An entry whose light is missing from the table, which should not happen, goes last in collection order.
void Renderables_sortByLight( const OpenGLStateBucket::Renderables& renderables, std::vector<std::uint32_t>& order ) {
	static std::vector<std::uint32_t> keys;
	static std::vector<std::uint32_t> starts;
	const std::size_t lights = g_lightIndexTable.size();
	keys.resize( renderables.size() );
	starts.assign( lights + 2, 0 );
	bool missed = false;
	for ( std::size_t i = 0; i < renderables.size(); ++i ) {
		const RendererLight* light = renderables[i].m_light;
		const auto found = std::lower_bound( g_lightIndexTable.begin(), g_lightIndexTable.end(), light );
		std::uint32_t key = std::uint32_t( lights ); // misses last
		if ( found != g_lightIndexTable.end() && *found == light ) {
			key = std::uint32_t( found - g_lightIndexTable.begin() );
		}
		else {
			missed = true;
		}
		keys[i] = key;
		++starts[key + 1];
	}
	ASSERT_MESSAGE( !missed, "light-pass entry whose light is not attached" );
	static_cast<void>( missed ); // unused when assertions are compiled out
	for ( std::size_t k = 1; k < starts.size(); ++k )
		starts[k] += starts[k - 1];
	order.resize( renderables.size() );
	for ( std::size_t i = 0; i < renderables.size(); ++i )
		order[starts[keys[i]]++] = std::uint32_t( i );
}

void Renderables_flush( OpenGLStateBucket::Renderables& renderables, OpenGLState& current, unsigned int globalstate, const Vector3& viewer ){
	const Matrix4* transform = 0;
	gl().glPushMatrix();

	if ( current.m_program != 0 && current.m_textureSkyBox != 0 && globalstate & RENDER_PROGRAM ) {
		current.m_program->setParameters( viewer, g_matrix4_identity, g_vector3_identity, g_vector3_identity, g_matrix4_identity );
	}

	// light passes of a light-major program are drawn grouped by light, so its cached light uniforms are uploaded once
	// per run of a light and transform rather than once per entry
	static std::vector<std::uint32_t> order;
	const bool lightMajor = current.m_program != 0 && current.m_program->lightMajor() && renderables.size() > 1;
	if ( lightMajor ) {
#if LIGHT_SORT_DEBUG
		static double s_sortSeconds = 0;
		static std::size_t s_sortEntries = 0;
		Timer sortTimer;
#endif
		Renderables_sortByLight( renderables, order );
#if LIGHT_SORT_DEBUG
		s_sortSeconds += sortTimer.elapsed_sec();
		s_sortEntries += renderables.size();
		{ // grouped: once a light's run ends, the light never appears again in this bucket
			std::set<const RendererLight*> finished;
			const RendererLight* last = 0;
			for ( std::uint32_t i : order ) {
				const RendererLight* light = renderables[i].m_light;
				if ( light != last ) {
					if ( last != 0 ) {
						finished.insert( last );
					}
					if ( finished.count( light ) != 0 ) {
						globalErrorStream() << "LIGHT_SORT_DEBUG: light-major bucket not grouped by light\n";
					}
					last = light;
				}
			}
		}
		if ( s_sortEntries > 100000 ) {
			globalOutputStream() << "LIGHT_SORT_DEBUG: sorted " << s_sortEntries << " light-pass entries in " << s_sortSeconds * 1000.0 << " ms\n";
			s_sortSeconds = 0;
			s_sortEntries = 0;
		}
#endif
	}

	const RendererLight* runLight = 0;
	const RendererLightParams* runParams = 0;
	for ( std::size_t entry = 0; entry < renderables.size(); ++entry ) {
		const auto& rend = renderables[lightMajor ? order[entry] : entry];
		//qglLoadMatrixf( i->m_transform );
		if ( !transform || ( transform != rend.m_transform && !matrix4_affine_equal( *transform, *rend.m_transform ) ) ) {
			count_transform();
			transform = rend.m_transform;
			gl().glPopMatrix();
			gl().glPushMatrix();
			gl().glMultMatrixf( reinterpret_cast<const float*>( transform ) );
			gl().glFrontFace( ( ( current.m_state & RENDER_CULLFACE ) != 0 && matrix4_handedness( *transform ) == MATRIX4_RIGHTHANDED ) ? GL_CW : GL_CCW );
		}

		count_prim();

		if ( rend.m_light != 0 && rend.m_light != runLight ) {
			// read once per run of entries of one light (lighting-preview-perf D3)
			runLight = rend.m_light;
			runParams = &runLight->params();
		}

		if ( current.m_program != 0 && rend.m_light != 0 && runParams->type != RendererLightParams::eDoom3 ) {
			// physical light: point, spot or sun
			++g_count_lightDraws;
			current.m_program->setLightParams( viewer, *rend.m_transform, *rend.m_light, *runParams );
			debug_string( "set light params" );
		}
		else if ( current.m_program != 0 && rend.m_light != 0 ) {
			const IShader& lightShader = static_cast<OpenGLShader*>( rend.m_light->getShader() )->getShader();
			if ( lightShader.firstLayer() != 0 ) {
				GLuint attenuation_xy = lightShader.firstLayer()->texture()->texture_number;
				GLuint attenuation_z = lightShader.lightFalloffImage() != 0
				                       ? lightShader.lightFalloffImage()->texture_number
				                       : static_cast<OpenGLShader*>( g_defaultPointLight )->getShader().lightFalloffImage()->texture_number;

				setTextureState( current.m_texture3, attenuation_xy, GL_TEXTURE3 );
				gl().glActiveTexture( GL_TEXTURE3 );
				gl().glBindTexture( GL_TEXTURE_2D, attenuation_xy );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER );

				setTextureState( current.m_texture4, attenuation_z, GL_TEXTURE4 );
				gl().glActiveTexture( GL_TEXTURE4 );
				gl().glBindTexture( GL_TEXTURE_2D, attenuation_z );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER );
				gl().glTexParameterf( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );


				AABB lightBounds( rend.m_light->aabb() );

				Matrix4 world2light( g_matrix4_identity );

				if ( rend.m_light->isProjected() ) {
					world2light = rend.m_light->projection();
					matrix4_multiply_by_matrix4( world2light, matrix4_transposed( rend.m_light->rotation() ) );
					matrix4_translate_by_vec3( world2light, vector3_negated( lightBounds.origin ) ); // world->lightBounds
				}
				if ( !rend.m_light->isProjected() ) {
					matrix4_translate_by_vec3( world2light, Vector3( 0.5f, 0.5f, 0.5f ) );
					matrix4_scale_by_vec3( world2light, Vector3( 0.5f, 0.5f, 0.5f ) );
					matrix4_scale_by_vec3( world2light, Vector3( 1.0f / lightBounds.extents.x(), 1.0f / lightBounds.extents.y(), 1.0f / lightBounds.extents.z() ) );
					matrix4_multiply_by_matrix4( world2light, matrix4_transposed( rend.m_light->rotation() ) );
					matrix4_translate_by_vec3( world2light, vector3_negated( lightBounds.origin ) ); // world->lightBounds
				}

				current.m_program->setParameters( viewer, *rend.m_transform, lightBounds.origin + rend.m_light->offset(), rend.m_light->colour(), world2light );
				debug_string( "set lightBounds parameters" );
			}
		}

		rend.m_renderable->render( current.m_state );
	}
	gl().glPopMatrix();
	renderables.clear();
}

void OpenGLStateBucket::render( OpenGLState& current, unsigned int globalstate, const Vector3& viewer ){
	if ( ( globalstate & m_state.m_state & RENDER_SCREEN ) != 0 ) {
		OpenGLState_apply( m_state, current, globalstate );
		debug_colour( "screen fill" );

		gl().glMatrixMode( GL_PROJECTION );
		gl().glPushMatrix();
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &g_matrix4_identity ) );

		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPushMatrix();
		gl().glLoadMatrixf( reinterpret_cast<const float*>( &g_matrix4_identity ) );

		gl().glBegin( GL_QUADS );
		gl().glVertex3f( -1, -1, 0 );
		gl().glVertex3f( 1, -1, 0 );
		gl().glVertex3f( 1, 1, 0 );
		gl().glVertex3f( -1, 1, 0 );
		gl().glEnd();

		gl().glMatrixMode( GL_PROJECTION );
		gl().glPopMatrix();

		gl().glMatrixMode( GL_MODELVIEW );
		gl().glPopMatrix();
	}
	else if ( !m_renderables.empty() ) {
		OpenGLState_apply( m_state, current, globalstate );
		Renderables_flush( m_renderables, current, globalstate, viewer );
	}
}


class OpenGLStateMap : public OpenGLStateLibrary
{
	typedef std::map<CopiedString, OpenGLState> States;
	States m_states;
public:
	~OpenGLStateMap(){
		ASSERT_MESSAGE( m_states.empty(), "OpenGLStateMap::~OpenGLStateMap: not empty" );
	}

	typedef States::iterator iterator;
	iterator begin(){
		return m_states.begin();
	}
	iterator end(){
		return m_states.end();
	}

	void getDefaultState( OpenGLState& state ) const override {
		OpenGLState_constructDefault( state );
	}

	void insert( const char* name, const OpenGLState& state ) override {
		bool inserted = m_states.insert( States::value_type( name, state ) ).second;
		ASSERT_MESSAGE( inserted, "OpenGLStateMap::insert: " << name << " already exists" );
	}
	void erase( const char* name ) override {
		std::size_t count = m_states.erase( name );
		ASSERT_MESSAGE( count == 1, "OpenGLStateMap::erase: " << name << " does not exist" );
	}

	iterator find( const char* name ){
		return m_states.find( name );
	}
};

OpenGLStateMap* g_openglStates = 0;

inline GLenum convertBlendFactor( BlendFactor factor ){
	switch ( factor )
	{
	case BLEND_ZERO:
		return GL_ZERO;
	case BLEND_ONE:
		return GL_ONE;
	case BLEND_SRC_COLOUR:
		return GL_SRC_COLOR;
	case BLEND_ONE_MINUS_SRC_COLOUR:
		return GL_ONE_MINUS_SRC_COLOR;
	case BLEND_SRC_ALPHA:
		return GL_SRC_ALPHA;
	case BLEND_ONE_MINUS_SRC_ALPHA:
		return GL_ONE_MINUS_SRC_ALPHA;
	case BLEND_DST_COLOUR:
		return GL_DST_COLOR;
	case BLEND_ONE_MINUS_DST_COLOUR:
		return GL_ONE_MINUS_DST_COLOR;
	case BLEND_DST_ALPHA:
		return GL_DST_ALPHA;
	case BLEND_ONE_MINUS_DST_ALPHA:
		return GL_ONE_MINUS_DST_ALPHA;
	case BLEND_SRC_ALPHA_SATURATE:
		return GL_SRC_ALPHA_SATURATE;
	}
	return GL_ZERO;
}

/// \todo Define special-case shaders in a data file.
void OpenGLShader::construct( const char* name ){
	OpenGLState& state = appendDefaultPass();
	switch ( name[0] )
	{
	case '{':	//add
		sscanf( name, "{%g %g %g}", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 1;
		state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_BLEND | RENDER_FILL | RENDER_COLOURWRITE /*| RENDER_DEPTHWRITE */| RENDER_LIGHTING;
		state.m_blend_src = GL_ONE;
		state.m_blend_dst = GL_ONE;
//		state.m_blend_src = GL_DST_COLOR;
//		state.m_blend_dst = GL_SRC_COLOR;
//		state.m_blend_src = GL_DST_COLOR;
//		state.m_blend_dst = GL_ONE;
		state.m_sort = OpenGLState::eSortTranslucent;
		break;

	case '(':	//fill
		sscanf( name, "(%g %g %g)", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 1;
		state.m_state = RENDER_FILL | RENDER_LIGHTING | RENDER_DEPTHTEST | RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
		state.m_sort = OpenGLState::eSortFullbright;
		break;

	case '[':	//blend
		sscanf( name, "[%g %g %g]", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 0.5f;
		state.m_state = RENDER_FILL | RENDER_LIGHTING | RENDER_DEPTHTEST | RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_BLEND;
		state.m_sort = OpenGLState::eSortTranslucent;
		break;

	case '<':	//wire
		sscanf( name, "<%g %g %g>", &state.m_colour[0], &state.m_colour[1], &state.m_colour[2] );
		state.m_colour[3] = 1;
		state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
		state.m_sort = OpenGLState::eSortFullbright;
		state.m_depthfunc = GL_LESS;
		state.m_linewidth = 1;
		state.m_pointsize = 1;
		break;

	case '$':
		{
			OpenGLStateMap::iterator i = g_openglStates->find( name );
			if ( i != g_openglStates->end() ) {
				state = ( *i ).second;
				break;
			}
		}
		if ( string_equal( name + 1, "TEXT" ) ) {
			state.m_state = RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_FILL | RENDER_TEXTURE | RENDER_BLEND | RENDER_TEXT;
			state.m_sort = OpenGLState::eSortText;
		}
		else if ( string_equal( name + 1, "POINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst;
			state.m_pointsize = 6;
		}
		else if ( string_equal( name + 1, "DEEPPOINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst;
			state.m_pointsize = 6;

			OpenGLState& hiddenLine = appendDefaultPass(); // glBeginQuery glEndQuery
			hiddenLine.m_state = RENDER_DEPTHTEST;
			hiddenLine.m_sort = OpenGLState::eSortControlFirst - 1;
			hiddenLine.m_pointsize = 6;
			hiddenLine.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "SELPOINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst + 1;
			state.m_pointsize = 4;
		}
		else if ( string_equal( name + 1, "BIGPOINT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortGUI1 + 1;
			state.m_pointsize = 6;
		}
		else if ( string_equal( name + 1, "PIVOT" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_linewidth = 2;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHTEST | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_linewidth = 2;
			hiddenLine.m_depthfunc = GL_GREATER;
		}
		else if ( string_equal( name + 1, "BLENDLINE" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_BLEND;
			state.m_sort = OpenGLState::eSortGUI0 - 1;
			state.m_linewidth = 1;
		}
		else if ( string_equal( name + 1, "LATTICE" ) ) {
			state.m_colour = Vector4( 1, 0.5, 0, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortControlFirst;
		}
		else if ( string_equal( name + 1, "WIREFRAME" ) ) {
			state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortFullbright;
		}
		else if ( string_equal( name + 1, "CAM_HIGHLIGHT" ) ) {
			state.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 0.3f );
			state.m_state = RENDER_FILL | RENDER_DEPTHTEST | RENDER_CULLFACE | RENDER_BLEND | RENDER_COLOURWRITE/* | RENDER_DEPTHWRITE*/;
			state.m_sort = OpenGLState::eSortHighlight;
			state.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "CAM_OVERLAY" ) ) {
#if 0
			state.m_state = RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortOverlayFirst;
#else
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_OFFSETLINE;
			state.m_sort = OpenGLState::eSortOverlayFirst + 1;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_colour = Vector4( 0.75, 0.75, 0.75, 1 );
			hiddenLine.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_OFFSETLINE | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortOverlayFirst;
			hiddenLine.m_depthfunc = GL_GREATER;
			hiddenLine.m_linestipple_factor = 2;
#endif
		}
		else if ( string_equal( name + 1, "CAM_WIRE" ) ) {
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE;// | RENDER_OFFSETLINE;
			state.m_colour = Vector4( 0.75, 0.75, 0.75, 1 );
			state.m_linewidth = 0.5;
			state.m_sort = OpenGLState::eSortOverlayFirst + 1;
			state.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "CAM_FACEWIRE" ) ) {
			state.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_OFFSETLINE;
			state.m_sort = OpenGLState::eSortOverlayFirst + 2;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_colour = Vector4( g_camwindow_globals.color_selbrushes3d, 1 );
			hiddenLine.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_OFFSETLINE | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortOverlayFirst + 1;
			hiddenLine.m_depthfunc = GL_GREATER;
			hiddenLine.m_linestipple_factor = 2;
		}
		else if ( string_equal( name + 1, "CAM_WORKZONE" ) ) {
			state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_BLEND | RENDER_COLOURARRAY | RENDER_OFFSETLINE | RENDER_SMOOTH;
			state.m_sort = OpenGLState::eSortOverlayFirst + 3;
			state.m_depthfunc = GL_LEQUAL;
		}
		else if ( string_equal( name + 1, "XY_OVERLAY" ) ) {
			state.m_colour = Vector4( g_xywindow_globals.color_selbrushes, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_LINESTIPPLE;
			state.m_sort = OpenGLState::eSortOverlayFirst;
			state.m_linewidth = 2;
			state.m_linestipple_factor = 3;
		}
		else if ( string_equal( name + 1, "DEBUG_CLIPPED" ) ) {
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortLast;
		}
		else if ( string_equal( name + 1, "POINTFILE" ) ) {
			state.m_colour = Vector4( 1, 0, 0, 1 );
			state.m_state = RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortFullbright;
			state.m_linewidth = 4;
		}
#if 0
		else if ( string_equal( name + 1, "LIGHT_SPHERE" ) ) {
			state.m_colour = Vector4( .15f * .95f, .15f * .95f, .15f * .95f, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_BLEND | RENDER_FILL | RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_blend_src = GL_ONE;
			state.m_blend_dst = GL_ONE;
			state.m_sort = OpenGLState::eSortTranslucent;
		}
		else if ( string_equal( name + 1, "Q3MAP2_LIGHT_SPHERE" ) ) {
			state.m_colour = Vector4( .05f, .05f, .05f, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_BLEND | RENDER_FILL;
			state.m_blend_src = GL_ONE;
			state.m_blend_dst = GL_ONE;
			state.m_sort = OpenGLState::eSortTranslucent;
		}
#endif // 0
		else if ( string_equal( name + 1, "PLANE_WIRE_OVERLAY" ) ) {
			state.m_colour = Vector4( 1, 1, 0, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_OFFSETLINE;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_depthfunc = GL_LEQUAL;
			state.m_linewidth = 2;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_colour = state.m_colour;
			hiddenLine.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_depthfunc = GL_GREATER;
			hiddenLine.m_linestipple_factor = 2;
		}
		else if ( string_equal( name + 1, "WIRE_OVERLAY" ) ) {
#if 0
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST;
			state.m_sort = OpenGLState::eSortOverlayFirst;
#else
			state.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_state = RENDER_COLOURARRAY | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_LINESTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_depthfunc = GL_GREATER;
#endif
		}
		else if ( string_equal( name + 1, "FLATSHADE_OVERLAY" ) ) {
			state.m_state = RENDER_CULLFACE | RENDER_LIGHTING | RENDER_SMOOTH | RENDER_SCALED | RENDER_COLOURARRAY | RENDER_FILL | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_OVERRIDE;
			state.m_sort = OpenGLState::eSortGUI1;
			state.m_depthfunc = GL_LEQUAL;

			OpenGLState& hiddenLine = appendDefaultPass();
			hiddenLine.m_state = RENDER_CULLFACE | RENDER_LIGHTING | RENDER_SMOOTH | RENDER_SCALED | RENDER_COLOURARRAY | RENDER_FILL | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_DEPTHTEST | RENDER_OVERRIDE | RENDER_POLYGONSTIPPLE;
			hiddenLine.m_sort = OpenGLState::eSortGUI0;
			hiddenLine.m_depthfunc = GL_GREATER;
		}
		else if ( string_equal( name + 1, "CLIPPER_OVERLAY" ) ) {
			state.m_colour = Vector4( g_xywindow_globals.color_clipper, 1 );
			state.m_state = RENDER_CULLFACE | RENDER_COLOURWRITE | RENDER_DEPTHWRITE | RENDER_FILL | RENDER_POLYGONSTIPPLE;
			state.m_sort = OpenGLState::eSortOverlayFirst;
		}
		else if ( string_equal( name + 1, "OVERBRIGHT" ) ) {
			const float lightScale = 2;
			state.m_colour = Vector4( Vector3( lightScale * 0.5f ), 0.5 );
			state.m_state = RENDER_FILL | RENDER_BLEND | RENDER_COLOURWRITE | RENDER_SCREEN;
			state.m_sort = OpenGLState::eSortOverbrighten;
			state.m_blend_src = GL_DST_COLOR;
			state.m_blend_dst = GL_SRC_COLOR;
		}
		else
		{
			// default to something recognisable.. =)
			ERROR_MESSAGE( "hardcoded renderstate not found" );
			state.m_colour = Vector4( 1, 0, 1, 1 );
			state.m_state = RENDER_COLOURWRITE | RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortFirst;
		}
		break;
	default:
		// construction from IShader
		m_shader = QERApp_Shader_ForName( name );

		const bool pbrLighting = g_ShaderCache->lightingEnabled() && ShaderCache_pbrGame();
		qtexture_t* skyImage = ( pbrLighting && ( m_shader->getFlags() & QER_SKY ) != 0 ) ? m_shader->getSkyImage() : nullptr;
		if ( pbrLighting && m_shader->hasFogParms() ) {
			// a fog face is not drawn in lighting mode (fog-preview design decision 9); the fog comes from the resolve. Selection
			// highlights use their own states and still draw.
			state.m_state = RENDER_FILL;
			state.m_sort = OpenGLState::eSortOpaque;
		}
		else if ( skyImage != nullptr && skyImage->texture_number != 0 && g_skyLitGLSL.created() ) {
			// a skyparms sky shows its own bytes, unlit, in its usual sort (fog-preview design decision 3)
			const bool farbox = !string_empty( m_shader->getSkyBoxName() );
			m_skyLitProgram = new GLSLSkyLitMaterialProgram( farbox, farbox ? Vector3( 1, 1, 1 ) : m_shader->getSkyStageColour() );
			state.m_state = RENDER_FILL | RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_COLOURWRITE | RENDER_PROGRAM;
			if ( farbox ) {
				state.m_textureSkyBox = skyImage->texture_number;
				state.m_state |= RENDER_CULLFACE;
			}
			else {
				state.m_texture = skyImage->texture_number;
				state.m_state |= RENDER_TEXTURE;
				if ( ( m_shader->getFlags() & QER_CULL ) == 0 || m_shader->getCull() == IShader::eCullBack ) {
					state.m_state |= RENDER_CULLFACE;
				}
			}
			state.m_colour = Vector4( 1, 1, 1, 1 );
			state.m_sort = OpenGLState::eSortFullbright;
			state.m_program = m_skyLitProgram;
		}
		else if ( pbrLighting && m_shader->isPreviewLit() && m_shader->getBaseColor() != 0 ) { // lit by the preview
			const unsigned int cull = ( m_shader->isDoubleSided() || ( ( m_shader->getFlags() & QER_CULL ) != 0 && m_shader->getCull() == IShader::eCullNone ) ) ? 0 : RENDER_CULLFACE;
			IShader::EAlphaFunc alphaFunc;
			float alphaRef;
			m_shader->getPreviewAlphaFunc( &alphaFunc, &alphaRef );
			const bool masked = alphaFunc != IShader::eAlways; // preview-lit shaders are never blended

			m_pbrBaseProgram = new GLSLPBRMaterialProgram( *m_shader, GLSLPBRMaterialProgram::eBase );
			m_pbrLightProgram = new GLSLPBRMaterialProgram( *m_shader, GLSLPBRMaterialProgram::eLight );

			// base pass: emissive + ambient + sky; also fills the depth buffer, honouring the alpha mask. RENDER_LIGHTING enables the
			// normal array for the sky term; with a program bound, the fixed-function lighting it also enables has no effect
			state.m_texture = m_shader->getBaseColor()->texture_number;
			state.m_texture1 = m_shader->getNormal()->texture_number;
			state.m_texture2 = m_shader->getMetallicRoughness()->texture_number;
			state.m_texture3 = m_shader->getOcclusion()->texture_number;
			state.m_texture4 = m_shader->getEmissive()->texture_number;
			state.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_SMOOTH | RENDER_PROGRAM | RENDER_LIGHTING | cull;
			state.m_colour = Vector4( 1, 1, 1, 1 );
			state.m_program = m_pbrBaseProgram;
			if ( masked ) {
				state.m_state |= RENDER_ALPHATEST;
				state.m_alphafunc = IShader_alphaFuncGL( alphaFunc );
				state.m_alpharef = alphaRef;
			}
			state.m_state |= RENDER_DEPTHWRITE;
			state.m_sort = OpenGLState::eSortOpaque;

			// one additive pass per light
			OpenGLState& lightPass = appendDefaultPass();
			lightPass.m_texture = state.m_texture;
			lightPass.m_texture1 = state.m_texture1;
			lightPass.m_texture2 = state.m_texture2;
			lightPass.m_texture3 = state.m_texture3;
			lightPass.m_texture4 = state.m_texture4;
			lightPass.m_state = RENDER_BLEND | RENDER_FILL | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_SMOOTH | RENDER_BUMP | RENDER_PROGRAM | RENDER_LIGHTING | cull;
			lightPass.m_colour = Vector4( 1, 1, 1, 1 );
			lightPass.m_program = m_pbrLightProgram;
			lightPass.m_depthfunc = GL_LEQUAL;
			lightPass.m_sort = OpenGLState::eSortMultiFirst;
			lightPass.m_blend_src = GL_ONE;
			lightPass.m_blend_dst = GL_ONE;
			if ( masked ) {
				lightPass.m_state |= RENDER_ALPHATEST;
				lightPass.m_alphafunc = IShader_alphaFuncGL( alphaFunc );
				lightPass.m_alpharef = alphaRef;
			}
		}
		else if ( g_ShaderCache->lightingEnabled() && ShaderCache_pbrGame() && m_shader->hasEmissive() && m_shader->getEmissive() != 0 && m_shader->getBaseColor() != 0
		       && ( m_shader->getFlags() & ( QER_SKY | QER_SURFSKY | QER_FOG ) ) == 0
		       && ( m_shader->isAllAdditive()
		         || ( ( m_shader->getFlags() & ( QER_NOLIGHTMAP | QER_TRANS ) ) == QER_NOLIGHTMAP && m_shader->getAlphaMode() != IShader::eAlphaBlend ) ) ) { // an emitter the preview doesn't light: linear HDR, no light passes; blended shaders that aren't all-additive keep their textured-mode state
			const unsigned int cull = ( m_shader->isDoubleSided() || ( ( m_shader->getFlags() & QER_CULL ) != 0 && m_shader->getCull() == IShader::eCullNone ) ) ? 0 : RENDER_CULLFACE;

			state.m_texture1 = m_shader->getNormal()->texture_number;
			state.m_texture2 = m_shader->getMetallicRoughness()->texture_number;
			state.m_texture4 = m_shader->getEmissive()->texture_number;
			state.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_SMOOTH | RENDER_PROGRAM | cull;
			state.m_colour = Vector4( 1, 1, 1, 1 );

			if ( m_shader->isAllAdditive() ) {
				// the emissive alone (ambient 0), added after the opaque surfaces with the stage's source factor
				m_pbrBaseProgram = new GLSLPBRMaterialProgram( *m_shader, GLSLPBRMaterialProgram::eAdditiveEmitter );
				state.m_texture = state.m_texture4;
				state.m_texture3 = m_shader->getOcclusion()->texture_number;
				state.m_state |= RENDER_BLEND;
				state.m_blend_src = m_shader->getEmissiveSrcAlpha() ? GL_SRC_ALPHA : GL_ONE;
				state.m_blend_dst = GL_ONE;
				state.m_depthfunc = GL_LEQUAL;
				state.m_sort = OpenGLState::eSortTranslucent;
			}
			else
			{
				// opaque (unblended) nolightmap: srgbToLinear( base ) * baseColorFactor + emissive, the stock fullbright result in linear light
				m_pbrBaseProgram = new GLSLPBRMaterialProgram( *m_shader, GLSLPBRMaterialProgram::eOpaqueEmitter );
				state.m_texture = m_shader->getBaseColor()->texture_number;
				state.m_texture3 = g_pbrWhiteTexture;
				IShader::EAlphaFunc alphaFunc;
				float alphaRef;
				m_shader->getPreviewAlphaFunc( &alphaFunc, &alphaRef );
				if ( alphaFunc != IShader::eAlways ) {
					state.m_state |= RENDER_ALPHATEST;
					state.m_alphafunc = IShader_alphaFuncGL( alphaFunc );
					state.m_alpharef = alphaRef;
				}
				state.m_state |= RENDER_DEPTHWRITE;
				state.m_sort = OpenGLState::eSortOpaque;
			}
			state.m_program = m_pbrBaseProgram;
		}
		else if ( g_ShaderCache->lightingEnabled() && m_shader->getBump() != 0 && m_shader->getBump()->texture_number != 0 ) { // is a bump shader
			state.m_state = RENDER_FILL | RENDER_CULLFACE | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_COLOURWRITE | RENDER_PROGRAM;
			state.m_colour = Vector4( 0, 0, 0, 1 );
			state.m_sort = OpenGLState::eSortOpaque;

			state.m_program = &g_depthFillGLSL;

			OpenGLState& bumpPass = appendDefaultPass();
			bumpPass.m_texture = m_shader->getDiffuse()->texture_number;
			bumpPass.m_texture1 = m_shader->getBump()->texture_number;
			bumpPass.m_texture2 = m_shader->getSpecular()->texture_number;

			bumpPass.m_state = RENDER_BLEND | RENDER_FILL | RENDER_CULLFACE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_SMOOTH | RENDER_BUMP | RENDER_PROGRAM | RENDER_LIGHTING;

			bumpPass.m_program = &g_bumpGLSL;

			bumpPass.m_depthfunc = GL_LEQUAL;
			bumpPass.m_sort = OpenGLState::eSortMultiFirst;
			bumpPass.m_blend_src = GL_ONE;
			bumpPass.m_blend_dst = GL_ONE;
		}
		else if( m_shader->getSkyBox() != nullptr && m_shader->getSkyBox()->texture_number != 0 )
		{
			state.m_texture = m_shader->getTexture()->texture_number;
			state.m_textureSkyBox = m_shader->getSkyBox()->texture_number;

			state.m_state = RENDER_FILL | RENDER_CULLFACE | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_DEPTHWRITE | RENDER_COLOURWRITE | RENDER_PROGRAM;
			state.m_colour = Vector4( m_shader->getTexture()->color, 1 );
			state.m_sort = OpenGLState::eSortFullbright;

			state.m_program = &g_skyboxGLSL;
		}
		else
		{
			state.m_texture = m_shader->getTexture()->texture_number;

			state.m_state = RENDER_FILL | RENDER_TEXTURE | RENDER_DEPTHTEST | RENDER_COLOURWRITE | RENDER_LIGHTING | RENDER_SMOOTH;
			if ( ( m_shader->getFlags() & QER_CULL ) != 0 ) {
				if ( m_shader->getCull() == IShader::eCullBack ) {
					state.m_state |= RENDER_CULLFACE;
				}
			}
			else
			{
				state.m_state |= RENDER_CULLFACE;
			}
			if ( ( m_shader->getFlags() & QER_ALPHATEST ) != 0 ) {
				state.m_state |= RENDER_ALPHATEST;
				IShader::EAlphaFunc alphafunc;
				m_shader->getAlphaFunc( &alphafunc, &state.m_alpharef );
				state.m_alphafunc = IShader_alphaFuncGL( alphafunc );
			}
			state.m_colour = Vector4( m_shader->getTexture()->color, 1 );

			if ( ( m_shader->getFlags() & QER_TRANS ) != 0 ) {
				state.m_state |= RENDER_BLEND;
				state.m_colour[3] = m_shader->getTrans();
				state.m_sort = OpenGLState::eSortTranslucent;
				BlendFunc blendFunc = m_shader->getBlendFunc();
				state.m_blend_src = convertBlendFactor( blendFunc.m_src );
				state.m_blend_dst = convertBlendFactor( blendFunc.m_dst );
				state.m_depthfunc = GL_LEQUAL;
//				if ( state.m_blend_src == GL_SRC_ALPHA || state.m_blend_dst == GL_SRC_ALPHA ) {
//					state.m_state |= RENDER_DEPTHWRITE;
//				}
			}
			else
			{
				state.m_state |= RENDER_DEPTHWRITE;
				state.m_sort = OpenGLState::eSortFullbright;
			}
		}
	}
}


#include "modulesystem/singletonmodule.h"
#include "modulesystem/moduleregistry.h"

class OpenGLStateLibraryAPI
{
	OpenGLStateMap m_stateMap;
public:
	typedef OpenGLStateLibrary Type;
	STRING_CONSTANT( Name, "*" );

	OpenGLStateLibraryAPI(){
		g_openglStates = &m_stateMap;
	}
	~OpenGLStateLibraryAPI(){
		g_openglStates = 0;
	}
	OpenGLStateLibrary* getTable(){
		return &m_stateMap;
	}
};

typedef SingletonModule<OpenGLStateLibraryAPI> OpenGLStateLibraryModule;
typedef Static<OpenGLStateLibraryModule> StaticOpenGLStateLibraryModule;
StaticRegisterModule staticRegisterOpenGLStateLibrary( StaticOpenGLStateLibraryModule::instance() );

class ShaderCacheDependencies : public GlobalShadersModuleRef, public GlobalTexturesModuleRef, public GlobalOpenGLStateLibraryModuleRef
{
public:
	ShaderCacheDependencies() :
		GlobalShadersModuleRef( GlobalRadiant().getRequiredGameDescriptionKeyValue( "shaders" ) ){
	}
};

class ShaderCacheAPI
{
	ShaderCache* m_shaderCache;
public:
	typedef ShaderCache Type;
	STRING_CONSTANT( Name, "*" );

	ShaderCacheAPI(){
		ShaderCache_Construct();

		m_shaderCache = GetShaderCache();
	}
	~ShaderCacheAPI(){
		ShaderCache_Destroy();
	}
	ShaderCache* getTable(){
		return m_shaderCache;
	}
};

typedef SingletonModule<ShaderCacheAPI, ShaderCacheDependencies> ShaderCacheModule;
typedef Static<ShaderCacheModule> StaticShaderCacheModule;
StaticRegisterModule staticRegisterShaderCache( StaticShaderCacheModule::instance() );
