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

#pragma once

#include <cstddef>

void ShaderCache_setBumpEnabled( bool enabled );
void ShaderCache_extensionsInitialised();

/// True while the PBR lighting preview is active: lighting mode renders with the PBR programs and HDR resolve.
/// It follows the "PBR lighting preview" preference of type="q3" games.
bool ShaderCache_pbrGame();
/// True when the game offers the "PBR lighting preview" preference (type="q3").
bool ShaderCache_pbrPreviewOffered();
/// The preference value. Setting it rebuilds the shader states; leave lighting mode first when turning it off.
bool ShaderCache_getPBRPreview();
void ShaderCache_setPBRPreview( bool enabled );

/// Called once by the render loop, after the scene passes and before the overlay passes
/// (or at the end if there are no overlays), so the camera can resolve the HDR target.
class RenderResolveHook
{
public:
	virtual void resolve() = 0;
};
void ShaderCache_setResolveHook( RenderResolveHook* hook );

/// \brief Tells the lighting-mode sky whether the camera's HDR target is bound this frame (false: the fallback draws to the window).
void ShaderCache_setHDRTargetBound( bool bound );

/// Draws a full-screen quad through the tonemap program, sampling \p hdrTexture, and writes \p depthTexture's depth into the bound
/// target (depth test GL_ALWAYS). \p skyDepthTexture marks the sky pixels the fog leaves alone. GL state is preserved.
void ShaderCache_drawTonemap( unsigned int hdrTexture, unsigned int depthTexture, unsigned int skyDepthTexture, float exposure );

struct ShadowCascadeCamera;
class Matrix4;

/// \brief Brings the shadow atlases up to date for this frame, if anything they depend on has changed.
/// Called from the camera before it binds its own target, in lighting draw mode while the PBR lighting preview is active; the atlases and
/// the framebuffer binding are restored before it returns. \p cameraView is the camera's modelview matrix,
/// which cascade selection needs. No-op in any other game or draw mode.
void ShaderCache_updateShadows( const ShadowCascadeCamera& camera, const Matrix4& cameraView );

/// \brief Frees the shadow atlases. Called when the camera leaves lighting mode, and on context loss.
void ShaderCache_releaseShadows();

/// \brief Binds the area lights' LTC tables (gl/ltc_ggx.bin) on texture unit 7 for the frame. Called from the camera
/// in lighting draw mode while the PBR lighting preview is active, whatever the shadow preference. No-op otherwise.
void ShaderCache_bindLightingTables();

/// \brief The renderer's counters for the last frame drawn (since Renderer_ResetStats), for the camera benchmark.
/// shadowRegions counts the shadow update of that frame, which runs before the reset. pbrLighting is true when the frame
/// drew in PBR lighting mode; the light counters are meaningful only then.
struct RendererCounts
{
	std::size_t prims;
	std::size_t lightDraws;
	std::size_t lightUploads;
	std::size_t shadowRegions;
	bool pbrLighting;
};
void Renderer_GetCounts( RendererCounts& counts );
