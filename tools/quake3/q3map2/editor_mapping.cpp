/* -------------------------------------------------------------------------------

   The face-key file maps/<name>.srfm, written by -bsp (openspec change
   q3map2-editor-mapping): for every triangle of every BSP draw surface, the
   brush face it came from in editor numbering. -light -shbake reads it to
   write the editor mapping file maps/<name>/<name>.shem. The formats are in
   libs/sheditormap.h.

   This file is part of NetRadiant-custom, under the GNU General Public License
   version 2 or later.

   ------------------------------------------------------------------------------- */

#include "q3map2.h"

#include "sheditormap.h"
#include "timer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <map>
#include <system_error>
#include <string>
#include <vector>

namespace
{

std::string g_sourcePath;
bool g_sourceIsRegion = false;

// Per BSP draw surface (indexed by its output number), the side of each
// triangle; a surface whose list does not match its triangle count gets none.
std::vector<std::vector<const side_t*>> g_surfaceSides;
int g_mismatchedSurfaces = 0;

} // namespace

void EditorMappingSetSource( const char* path, bool region ) {
	g_sourcePath = path;
	g_sourceIsRegion = region;
}

void EditorMappingAddSurface( const mapDrawSurface_t& ds ) {
	if ( ds.outputNum < 0 || ds.outputNum >= int( bspDrawSurfaces.size() ) ) {
		return;
	}
	const bspDrawSurface_t& out = bspDrawSurfaces[ds.outputNum];
	if ( size_t( ds.outputNum ) >= g_surfaceSides.size() ) {
		g_surfaceSides.resize( ds.outputNum + 1 );
	}
	if ( ds.triangleSides.empty() ) {
		return;
	}
	if ( ds.triangleSides.size() * 3 != size_t( out.numIndexes ) ) {
		++g_mismatchedSurfaces;
		return;
	}
	g_surfaceSides[ds.outputNum] = ds.triangleSides;
}

/* `path` is the map's path, with or without an extension (-bsp passes maps/<name>, -light
   maps/<name>.bsp) */
std::string EditorFaceKeyPath( const char* path ) {
	return StringStream( PathExtensionless( path ), ".srfm" ).c_str();
}

std::string EditorMappingPath( const char* path ) {
	return StringStream( PathExtensionless( path ), '/', PathFilename( path ), ".shem" ).c_str();
}

void RemoveEditorMappingFiles( const char* path ) {
	remove( EditorFaceKeyPath( path ).c_str() );
	remove( EditorMappingPath( path ).c_str() );
}

/* Builds the face table from the recorded sides and writes it. A failure warns
   and leaves no .srfm (RemoveEditorMappingFiles ran first). */
void WriteEditorFaceKeyFile( const char* path ) {
	using namespace sheditormap;

	const std::string srfmPath = EditorFaceKeyPath( path );
	Sys_Printf( "--- WriteEditorFaceKeyFile ---\n" );

	SRFMFile file;
	file.flags = g_sourceIsRegion ? c_flagRegion : 0;

	/* map hash: the bytes of the source file this run compiled */
	{
		std::FILE* f = g_sourcePath.empty() ? nullptr : std::fopen( g_sourcePath.c_str(), "rb" );
		if ( f == nullptr ) {
			Sys_Warning( "Editor face keys: cannot read the map source %s; no %s written\n", g_sourcePath.c_str(), srfmPath.c_str() );
			return;
		}
		Fnv1a64 hash;
		unsigned char buffer[65536];
		size_t n;
		while ( ( n = std::fread( buffer, 1, sizeof( buffer ), f ) ) > 0 ) {
			hash.bytes( buffer, n );
		}
		std::fclose( f );
		file.mapHash = hash.value();
	}

	/* geometry hash over the BSP draw surfaces */
	{
		Fnv1a64 hash;
		for ( const bspDrawSurface_t& out : bspDrawSurfaces ) {
			HashSurface( hash, uint32_t( out.surfaceType ),
			             out.numVerts > 0 ? &bspDrawVerts[out.firstVert].xyz : nullptr, uint32_t( out.numVerts ), sizeof( bspDrawVert_t ),
			             out.numIndexes > 0 ? &bspDrawIndexes[out.firstIndex] : nullptr, uint32_t( out.numIndexes ) );
		}
		file.geometryHash = hash.value();
	}

	/* faces by key, from the first side seen with each key */
	struct Record
	{
		const side_t* side;
		uint32_t index = 0;
	};
	std::map<FaceKey, Record> faces;
	for ( const auto& sides : g_surfaceSides ) {
		for ( const side_t* side : sides ) {
			if ( side != nullptr && side->mapSideNum >= 0 && side->mapEntityNum >= 0 && side->mapPrimitiveNum >= 0 ) {
				faces.emplace( FaceKey{ uint32_t( side->mapEntityNum ), uint32_t( side->mapPrimitiveNum ), uint32_t( side->mapSideNum ) }, Record{ side } );
			}
		}
	}

	/* shaders sorted by name */
	std::map<std::string, uint32_t> shaders;
	for ( const auto& [key, record] : faces ) {
		shaders.emplace( record.side->mapShader.c_str(), 0 );
	}
	for ( auto& [name, index] : shaders ) {
		index = file.shaders.size();
		file.shaders.push_back( name );
	}

	for ( auto& [key, record] : faces ) {
		const side_t& side = *record.side;
		const plane_t& plane = mapplanes[side.planenum];
		SRFMFace face;
		face.key = key;
		face.shader = shaders[side.mapShader.c_str()];
		/* q3map2's plane is in model coordinates: n . (p_map - offset) = d */
		face.plane[0] = plane.normal()[0];
		face.plane[1] = plane.normal()[1];
		face.plane[2] = plane.normal()[2];
		face.plane[3] = plane.dist() + vector3_dot( plane.normal(), side.mapOffset );
		face.offset[0] = side.mapOffset[0];
		face.offset[1] = side.mapOffset[1];
		face.offset[2] = side.mapOffset[2];
		record.index = file.faces.size();
		file.faces.push_back( face );
	}

	/* per surface and triangle, in BSP order */
	size_t keyed = 0;
	for ( size_t s = 0; s < bspDrawSurfaces.size(); ++s ) {
		const uint32_t triangles = uint32_t( bspDrawSurfaces[s].numIndexes / 3 );
		file.surfaceTriangles.push_back( triangles );
		const std::vector<const side_t*>* sides = s < g_surfaceSides.size() && g_surfaceSides[s].size() == triangles ? &g_surfaceSides[s] : nullptr;
		for ( uint32_t t = 0; t < triangles; ++t ) {
			const side_t* side = sides != nullptr ? ( *sides )[t] : nullptr;
			uint32_t index = c_noFace;
			if ( side != nullptr && side->mapSideNum >= 0 && side->mapEntityNum >= 0 && side->mapPrimitiveNum >= 0 ) {
				index = faces.at( FaceKey{ uint32_t( side->mapEntityNum ), uint32_t( side->mapPrimitiveNum ), uint32_t( side->mapSideNum ) } ).index;
				++keyed;
			}
			file.triangleFaces.push_back( index );
		}
	}

	std::string error;
	if ( !SaveSRFM( file, srfmPath.c_str(), &error ) ) {
		Sys_Warning( "Editor face keys not written: %s\n", error.c_str() );
		remove( srfmPath.c_str() );
		return;
	}
	Sys_Printf( "Wrote %s: %zu faces, %zu of %zu triangles keyed\n", srfmPath.c_str(), file.faces.size(), keyed, file.triangleFaces.size() );
	if ( g_mismatchedSurfaces > 0 ) {
		Sys_FPrintf( SYS_VRB, "%9d surfaces left unkeyed (triangle list changed after keying)\n", g_mismatchedSurfaces );
	}
}



/* -------------------------------------------------------------------------------

   The editor mapping file maps/<name>/<name>.shem, written by -light -shbake after
   the side file (design decisions 5-7): per keyed brush face, a texture in the
   luxel lattice of its dominant raw lightmap, sampled from the indirect bake's
   bsp SH luxels, with rows taking .map coordinates.

   ------------------------------------------------------------------------------- */

namespace
{

struct V2
{
	double x = 0, y = 0;
};

double Cross2( const V2& a, const V2& b, const V2& c ) {
	return ( b.x - a.x ) * ( c.y - a.y ) - ( b.y - a.y ) * ( c.x - a.x );
}

/* the area of the axis-aligned square [x, x+1) x [y, y+1) inside triangle t (any winding) */
double SquareTriangleOverlap( const V2 t[3], double x, double y ) {
	std::vector<V2> poly = { { x, y }, { x + 1, y }, { x + 1, y + 1 }, { x, y + 1 } };
	const double orient = Cross2( t[0], t[1], t[2] ) >= 0 ? 1.0 : -1.0;
	for ( int e = 0; e < 3 && !poly.empty(); ++e ) {
		const V2& a = t[e];
		const V2& b = t[( e + 1 ) % 3];
		std::vector<V2> out;
		for ( size_t i = 0; i < poly.size(); ++i ) {
			const V2& p = poly[i];
			const V2& q = poly[( i + 1 ) % poly.size()];
			const double dp = orient * Cross2( a, b, p );
			const double dq = orient * Cross2( a, b, q );
			if ( dp >= 0 ) {
				out.push_back( p );
			}
			if ( ( dp >= 0 ) != ( dq >= 0 ) ) {
				const double f = dp / ( dp - dq );
				out.push_back( { p.x + f * ( q.x - p.x ), p.y + f * ( q.y - p.y ) } );
			}
		}
		poly.swap( out );
	}
	double area = 0;
	for ( size_t i = 0; i < poly.size(); ++i ) {
		const V2& p = poly[i];
		const V2& q = poly[( i + 1 ) % poly.size()];
		area += p.x * q.y - q.x * p.y;
	}
	return std::fabs( area ) * 0.5;
}

/* the closest point to p in triangle t, and its squared distance (0 inside) */
V2 ClosestInTriangle( const V2 t[3], const V2& p, double& distanceSquared ) {
	const double area = Cross2( t[0], t[1], t[2] );
	if ( area != 0 ) {
		const double w0 = Cross2( t[1], t[2], p ) / area;
		const double w1 = Cross2( t[2], t[0], p ) / area;
		const double w2 = Cross2( t[0], t[1], p ) / area;
		if ( w0 >= -1e-9 && w1 >= -1e-9 && w2 >= -1e-9 ) {
			distanceSquared = 0;
			return p;
		}
	}
	V2 best = t[0];
	distanceSquared = std::numeric_limits<double>::max();
	for ( int e = 0; e < 3; ++e ) {
		const V2& a = t[e];
		const V2& b = t[( e + 1 ) % 3];
		const double lx = b.x - a.x, ly = b.y - a.y;
		const double len2 = lx * lx + ly * ly;
		double f = len2 > 0 ? ( ( p.x - a.x ) * lx + ( p.y - a.y ) * ly ) / len2 : 0;
		f = std::clamp( f, 0.0, 1.0 );
		const V2 q{ a.x + f * lx, a.y + f * ly };
		const double d2 = ( p.x - q.x ) * ( p.x - q.x ) + ( p.y - q.y ) * ( p.y - q.y );
		if ( d2 < distanceSquared ) {
			distanceSquared = d2;
			best = q;
		}
	}
	return best;
}

/* the two in-plane axes of a raw lightmap's projection */
void ProjectionAxes( int axisNum, int& axisS, int& axisT ) {
	axisS = axisNum == 0 ? 1 : 0;
	axisT = axisNum == 2 ? 1 : 2;
}

struct Projection
{
	DoubleVector3 origin;
	double scale; /* 1 / actualSampleSize */
	int axisNum, axisS, axisT;

	explicit Projection( const rawLightmap_t& lm ) {
		Vector3 o, vecs[2];
		RawLightmapProjection( lm, o, vecs );
		origin = o;
		axisNum = lm.axisNum;
		ProjectionAxes( axisNum, axisS, axisT );
		scale = vecs[0][axisS];
	}
	/* luxel-space coordinates: luxel x covers [x, x+1) */
	V2 luxel( const DoubleVector3& p ) const {
		return { ( p[axisS] - origin[axisS] ) * scale + 0.5, ( p[axisT] - origin[axisT] ) * scale + 0.5 };
	}
	/* the point on plane n . p = d with luxel-space coordinates a */
	DoubleVector3 point( const V2& a, const DoubleVector3& n, double d ) const {
		DoubleVector3 p( 0, 0, 0 );
		p[axisS] = origin[axisS] + ( a.x - 0.5 ) / scale;
		p[axisT] = origin[axisT] + ( a.y - 0.5 ) / scale;
		p[axisNum] = ( d - n[axisS] * p[axisS] - n[axisT] * p[axisT] ) / n[axisNum];
		return p;
	}
};

struct FaceTriangle
{
	int surface;
	const rawLightmap_t* lm;
	DoubleVector3 xyz[3]; /* yDrawVerts space */
	Vector2 stored[3];    /* yDrawVerts lightmap[ 0 ] / superSample */
};

} // namespace

void WriteEditorMappingFile() {
	using namespace sheditormap;
	Sys_Printf( "--- WriteEditorMappingFile ---\n" );
	const Timer timer;

	const std::string srfmPath = EditorFaceKeyPath( source );
	const std::string shemPath = EditorMappingPath( source );

	std::string error;
	const auto keys = LoadSRFM( srfmPath.c_str(), &error );
	if ( !keys ) {
		Sys_Warning( "Editor mapping not written: the face-key file %s is missing or unreadable (%s); recompile with -bsp\n", srfmPath.c_str(), error.c_str() );
		return;
	}
	/* the face-key file must describe this bsp */
	{
		const char* mismatch = nullptr;
		Fnv1a64 hash;
		for ( const bspDrawSurface_t& out : bspDrawSurfaces ) {
			HashSurface( hash, uint32_t( out.surfaceType ),
			             out.numVerts > 0 ? &bspDrawVerts[out.firstVert].xyz : nullptr, uint32_t( out.numVerts ), sizeof( bspDrawVert_t ),
			             out.numIndexes > 0 ? &bspDrawIndexes[out.firstIndex] : nullptr, uint32_t( out.numIndexes ) );
		}
		if ( keys->surfaceTriangles.size() != bspDrawSurfaces.size() ) {
			mismatch = "surface count";
		}
		else {
			for ( size_t s = 0; s < bspDrawSurfaces.size() && mismatch == nullptr; ++s ) {
				if ( keys->surfaceTriangles[s] != uint32_t( bspDrawSurfaces[s].numIndexes / 3 ) ) {
					mismatch = "per-surface triangle counts";
				}
			}
		}
		if ( mismatch == nullptr && keys->geometryHash != hash.value() ) {
			mismatch = "geometry hash";
		}
		if ( mismatch != nullptr ) {
			Sys_Warning( "Editor mapping not written: the face-key file %s does not match the BSP (%s differs); recompile with -bsp\n", srfmPath.c_str(), mismatch );
			return;
		}
	}

	/* the BSP origin key per surface, summed over every entity naming the model (_clone/_ins
	   entities share their parent's), exactly as SetEntityOrigins adds them to yDrawVerts */
	std::vector<DoubleVector3> surfaceKey( bspDrawSurfaces.size(), DoubleVector3( 0, 0, 0 ) );
	for ( const auto& e : entities ) {
		const char* model = e.valueForKey( "model" );
		Vector3 origin( 0 );
		if ( model[0] != '*' || !e.read_keyvalue( origin, "origin" ) ) {
			continue;
		}
		const bspModel_t& dm = bspModels[atoi( model + 1 )];
		for ( int s = dm.firstBSPSurface; s < dm.firstBSPSurface + dm.numBSPSurfaces; ++s ) {
			surfaceKey[s] += origin;
		}
	}

	/* group the lightmapped triangles by face */
	std::vector<std::vector<FaceTriangle>> faceTriangles( keys->faces.size() );
	std::vector<uint8_t> faceNonplanar( keys->faces.size(), 0 ), faceAutosprite( keys->faces.size(), 0 );
	size_t first = 0;
	for ( size_t s = 0; s < bspDrawSurfaces.size(); first += keys->surfaceTriangles[s], ++s ) {
		const bspDrawSurface_t& ds = bspDrawSurfaces[s];
		const surfaceInfo_t& info = surfaceInfos[s];
		const rawLightmap_t* lm = info.lm;
		if ( info.parentSurfaceNum >= 0 || lm == nullptr || ds.lightmapNum[0] < 0 || lm->bspShLuxels == nullptr ) {
			continue; /* _skybox copies, vertex-lit and unlit surfaces contribute nothing */
		}
		for ( uint32_t t = 0; t < keys->surfaceTriangles[s]; ++t ) {
			const uint32_t f = keys->triangleFaces[first + t];
			if ( f == c_noFace ) {
				continue;
			}
			if ( lm->plane == nullptr ) {
				faceNonplanar[f] = 1;
			}
			if ( info.si->autosprite ) {
				faceAutosprite[f] = 1;
			}
			FaceTriangle& tri = faceTriangles[f].emplace_back();
			tri.surface = int( s );
			tri.lm = lm;
			for ( int k = 0; k < 3; ++k ) {
				const bspDrawVert_t& dv = yDrawVerts[ds.firstVert + bspDrawIndexes[ds.firstIndex + 3 * t + k]];
				tri.xyz[k] = dv.xyz;
				tri.stored[k] = dv.lightmap[0] / float( superSample );
			}
		}
	}

	SHEMFile file;
	file.flags = keys->flags;
	file.mapHash = keys->mapHash;
	file.geometryHash = keys->geometryHash;
	std::map<std::string, uint32_t> shaderIndex;

	size_t exact = 0, nonplanar = 0, autosprite = 0, oversize = 0, uncovered = 0, texels = 0, selfCheckMisses = 0;
	double worstSelfCheck = 0;
	for ( size_t f = 0; f < keys->faces.size(); ++f ) {
		const std::vector<FaceTriangle>& tris = faceTriangles[f];
		if ( tris.empty() ) {
			continue;
		}
		if ( faceNonplanar[f] ) {
			++nonplanar;
			continue;
		}
		if ( faceAutosprite[f] ) {
			++autosprite;
			continue;
		}
		const SRFMFace& key = keys->faces[f];
		const DoubleVector3 n( key.plane[0], key.plane[1], key.plane[2] );
		const DoubleVector3 offset( key.offset[0], key.offset[1], key.offset[2] );
		const DoubleVector3 entityKey = surfaceKey[tris.front().surface];
		/* p_y = p_map - offset + key */
		const DoubleVector3 shift = entityKey - offset;
		const double dY = key.plane[3] + vector3_dot( n, shift );

		/* the dominant raw lightmap by area (lowest raw lightmap index on ties) */
		std::map<const rawLightmap_t*, double> areas;
		for ( const FaceTriangle& tri : tris ) {
			areas[tri.lm] += 0.5 * vector3_length( vector3_cross( tri.xyz[1] - tri.xyz[0], tri.xyz[2] - tri.xyz[0] ) );
		}
		const rawLightmap_t* frame = nullptr;
		for ( const auto& [lm, area] : areas ) { /* rawLightmaps is one array: pointer order is index order */
			if ( frame == nullptr || area > areas[frame] ) {
				frame = lm;
			}
		}
		const Projection frameProjection( *frame );

		/* self-check: each vertex's projection equals the lightmap coordinate -light stored */
		for ( const FaceTriangle& tri : tris ) {
			const Projection p( *tri.lm );
			for ( int k = 0; k < 3; ++k ) {
				const V2 a = p.luxel( tri.xyz[k] );
				const double miss = std::max( std::fabs( a.x - tri.stored[k][0] ), std::fabs( a.y - tri.stored[k][1] ) );
				worstSelfCheck = std::max( worstSelfCheck, miss );
				if ( miss > 1e-3 ) {
					++selfCheckMisses;
				}
			}
		}

		/* triangles in frame luxel space */
		std::vector<std::array<V2, 3>> frameTris( tris.size() );
		double minX = std::numeric_limits<double>::max(), minY = minX, maxX = -minX, maxY = -minX;
		for ( size_t t = 0; t < tris.size(); ++t ) {
			for ( int k = 0; k < 3; ++k ) {
				const V2 a = frameProjection.luxel( tris[t].xyz[k] );
				frameTris[t][k] = a;
				minX = std::min( minX, a.x );
				maxX = std::max( maxX, a.x );
				minY = std::min( minY, a.y );
				maxY = std::max( maxY, a.y );
			}
		}
		/* covered luxels of the frame lattice by square overlap, then the tight rectangle */
		const int gx0 = int( std::floor( minX ) ) - 1, gy0 = int( std::floor( minY ) ) - 1;
		const int gw = int( std::ceil( maxX ) ) + 1 - gx0, gh = int( std::ceil( maxY ) ) + 1 - gy0;
		if ( gw > int( c_maxTextureSide ) || gh > int( c_maxTextureSide ) ) {
			++oversize;
			continue;
		}
		std::vector<uint8_t> coveredGrid( size_t( gw ) * gh, 0 );
		int cx0 = std::numeric_limits<int>::max(), cy0 = cx0, cx1 = std::numeric_limits<int>::min(), cy1 = cx1;
		for ( int y = 0; y < gh; ++y ) {
			for ( int x = 0; x < gw; ++x ) {
				for ( const auto& t : frameTris ) {
					if ( SquareTriangleOverlap( t.data(), gx0 + x, gy0 + y ) > 1e-6 ) {
						coveredGrid[size_t( y ) * gw + x] = 1;
						cx0 = std::min( cx0, gx0 + x );
						cx1 = std::max( cx1, gx0 + x );
						cy0 = std::min( cy0, gy0 + y );
						cy1 = std::max( cy1, gy0 + y );
						break;
					}
				}
			}
		}
		if ( cx0 > cx1 ) {
			++uncovered; /* degenerate: no texel square overlaps a triangle */
			continue;
		}
		const int x0 = cx0 - 1, y0 = cy0 - 1;
		const int width = cx1 - cx0 + 3, height = cy1 - cy0 + 3;
		if ( width > int( c_maxTextureSide ) || height > int( c_maxTextureSide ) ) {
			++oversize;
			continue;
		}

		SHEMFace& face = file.faces.emplace_back();
		face.key = key.key;
		const std::string shader = keys->shaders[key.shader];
		face.shader = shaderIndex.emplace( shader, uint32_t( shaderIndex.size() ) ).first->second;
		std::copy_n( key.plane, 4, face.plane );
		face.width = width;
		face.height = height;
		face.texelSize = float( frame->actualSampleSize );
		/* u = scale (p_map - offset + key - origin)[S] + 0.5 - x0 */
		const double scale = frameProjection.scale;
		face.rowU[0] = face.rowU[1] = face.rowU[2] = 0;
		face.rowV[0] = face.rowV[1] = face.rowV[2] = 0;
		face.rowU[frameProjection.axisS] = float( scale );
		face.rowV[frameProjection.axisT] = float( scale );
		face.rowU[3] = float( scale * ( shift[frameProjection.axisS] - frameProjection.origin[frameProjection.axisS] ) + 0.5 - x0 );
		face.rowV[3] = float( scale * ( shift[frameProjection.axisT] - frameProjection.origin[frameProjection.axisT] ) + 0.5 - y0 );

		/* self-check the rows on the frame's own triangles: map position -> stored coordinate */
		for ( const FaceTriangle& tri : tris ) {
			if ( tri.lm != frame ) {
				continue;
			}
			for ( int k = 0; k < 3; ++k ) {
				const DoubleVector3 pMap = tri.xyz[k] - shift;
				const double u = face.rowU[0] * pMap[0] + face.rowU[1] * pMap[1] + face.rowU[2] * pMap[2] + face.rowU[3] + x0;
				const double v = face.rowV[0] * pMap[0] + face.rowV[1] * pMap[1] + face.rowV[2] * pMap[2] + face.rowV[3] + y0;
				const double miss = std::max( std::fabs( u - tri.stored[k][0] ), std::fabs( v - tri.stored[k][1] ) );
				worstSelfCheck = std::max( worstSelfCheck, miss );
				if ( miss > 1e-3 ) {
					++selfCheckMisses;
				}
			}
		}

		const size_t count = size_t( width ) * height;
		face.coeffs.assign( count * c_coeffsPerTexel, 0.0f );
		face.visibility.assign( count, 0.0f );
		face.mask.assign( count, 0 );
		bool allFrame = true;
		for ( const FaceTriangle& tri : tris ) {
			allFrame = allFrame && tri.lm == frame;
		}
		exact += allFrame ? 1 : 0;

		for ( int j = 0; j < height; ++j ) {
			for ( int i = 0; i < width; ++i ) {
				const int gx = x0 + i - gx0, gy = y0 + j - gy0;
				if ( gx < 0 || gy < 0 || gx >= gw || gy >= gh || !coveredGrid[size_t( gy ) * gw + gx] ) {
					continue;
				}
				const V2 centre{ x0 + i + 0.5, y0 + j + 0.5 };
				/* the triangle containing the centre, else the nearest (lowest index on ties) */
				size_t best = 0;
				double bestD2 = std::numeric_limits<double>::max();
				V2 clamped = centre;
				for ( size_t t = 0; t < frameTris.size(); ++t ) {
					double d2;
					const V2 q = ClosestInTriangle( frameTris[t].data(), centre, d2 );
					if ( d2 < bestD2 ) {
						bestD2 = d2;
						best = t;
						clamped = q;
						if ( d2 == 0 ) {
							break;
						}
					}
				}
				const rawLightmap_t& lm = *tris[best].lm;
				ShLuxel value;
				value.set( 0 );
				bool have = false;
				if ( &lm == frame ) {
					const int lx = x0 + i, ly = y0 + j;
					if ( lx >= 0 && ly >= 0 && lx < lm.w && ly < lm.h ) {
						const ShLuxel& luxel = lm.getBspShLuxel( lx, ly );
						if ( !( luxel.visibility < 0 ) ) {
							value = luxel;
							have = true;
						}
					}
				}
				else {
					/* bilinear in the triangle's own lightmap at the centre clamped into it */
					const Projection p( lm );
					const DoubleVector3 world = frameProjection.point( clamped, n, dY );
					const V2 a = p.luxel( world );
					const double sx = a.x - 0.5, sy = a.y - 0.5;
					const int bx = int( std::floor( sx ) ), by = int( std::floor( sy ) );
					const double fx = sx - bx, fy = sy - by;
					double total = 0;
					for ( int k = 0; k < 4; ++k ) {
						const int tx = std::clamp( bx + ( k & 1 ), 0, lm.w - 1 );
						const int ty = std::clamp( by + ( k >> 1 ), 0, lm.h - 1 );
						const double w = ( ( k & 1 ) ? fx : 1 - fx ) * ( ( k >> 1 ) ? fy : 1 - fy );
						const ShLuxel& luxel = lm.getBspShLuxel( tx, ty );
						if ( luxel.visibility < 0 || w <= 0 ) {
							continue;
						}
						for ( size_t c = 0; c < 9; ++c ) {
							value.sh[c] += luxel.sh[c] * float( w );
						}
						value.visibility += luxel.visibility * float( w );
						total += w;
					}
					if ( total > 0 ) {
						value *= float( 1.0 / total );
						value.visibility = std::clamp( value.visibility, 0.0f, 1.0f );
						have = true;
					}
				}
				if ( have ) {
					const size_t t = size_t( j ) * width + i;
					for ( size_t k = 0; k < 9; ++k ) {
						for ( int c = 0; c < 3; ++c ) {
							face.coeffs[( t * 9 + k ) * 3 + c] = value.sh[k][c];
						}
					}
					face.visibility[t] = value.visibility;
					face.mask[t] = 1;
				}
			}
		}

		/* the border: a mask-0 texel next to mask-1 ones holds their mean */
		const std::vector<float> coeffs = face.coeffs;
		const std::vector<float> visibility = face.visibility;
		for ( int j = 0; j < height; ++j ) {
			for ( int i = 0; i < width; ++i ) {
				const size_t t = size_t( j ) * width + i;
				if ( face.mask[t] ) {
					continue;
				}
				int neighbours = 0;
				double sum[c_coeffsPerTexel + 1] = {};
				for ( int dy = -1; dy <= 1; ++dy ) {
					for ( int dx = -1; dx <= 1; ++dx ) {
						const int x = i + dx, y = j + dy;
						if ( ( dx == 0 && dy == 0 ) || x < 0 || y < 0 || x >= width || y >= height || !face.mask[size_t( y ) * width + x] ) {
							continue;
						}
						const size_t u = size_t( y ) * width + x;
						for ( int c = 0; c < c_coeffsPerTexel; ++c ) {
							sum[c] += coeffs[u * c_coeffsPerTexel + c];
						}
						sum[c_coeffsPerTexel] += visibility[u];
						++neighbours;
					}
				}
				for ( int c = 0; c < c_coeffsPerTexel; ++c ) {
					face.coeffs[t * c_coeffsPerTexel + c] = neighbours ? float( sum[c] / neighbours ) : 0.0f;
				}
				face.visibility[t] = neighbours ? std::clamp( float( sum[c_coeffsPerTexel] / neighbours ), 0.0f, 1.0f ) : 0.0f;
			}
		}
		texels += count;
	}

	if ( selfCheckMisses > 0 ) {
		Sys_Warning( "Editor mapping: %zu lightmap coordinates differ from the projection by more than 1e-3 luxel (worst %g)\n", selfCheckMisses, worstSelfCheck );
	}

	/* shaders in first-use order of the sorted faces */
	file.shaders.resize( shaderIndex.size() );
	for ( const auto& [name, index] : shaderIndex ) {
		file.shaders[index] = name;
	}

	if ( !SaveSHEM( file, shemPath.c_str(), &error ) ) {
		Sys_Warning( "Editor mapping not written: %s\n", error.c_str() );
		return;
	}
	std::error_code ec;
	const uintmax_t bytes = std::filesystem::file_size( shemPath, ec );
	Sys_Printf( "Editor mapping: %zu faces written (%zu exact copies), left out %zu nonplanar, %zu autosprite, %zu oversize, %zu uncovered; %zu texels, %ju bytes\n",
	            file.faces.size(), exact, nonplanar, autosprite, oversize, uncovered, texels, ec ? uintmax_t( 0 ) : bytes );
	Sys_Printf( "Wrote %s in %.2f seconds (self-check worst %g luxel)\n", shemPath.c_str(), timer.elapsed_sec(), worstSelfCheck );
}
