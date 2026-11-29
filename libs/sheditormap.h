/* -------------------------------------------------------------------------------

   The SH editor mapping (openspec change q3map2-editor-mapping, capability
   q3map2-editor-mapping): two editor-only files written by q3map2 and read by
   the editor's lighting preview.

   - The face-key file `maps/<name>.srfm`, written by -bsp: for every triangle
     of every BSP draw surface, the brush face it came from, keyed in the
     editor's own numbering, with each face's shader and plane.
   - The editor mapping file `maps/<name>/<name>.shem`, written by
     -light -shbake from the face-key file and the indirect bake: per keyed
     brush face, an affine map from `.map` position to texels and a small
     texture of the indirect bake's L0-L2 RGB SH and sky visibility, with a
     coverage mask.

   Neither file enters a pk3 or renderer_sh. Header-only, depending on the
   standard library alone, building under -fno-exceptions -fno-rtti, and shared
   by q3map2 (writer) and the editor (reader). Tested by
   libs/sheditormap_test.cpp through `make test-sh-editor-map`.

   Face key. A brush face is (entity, primitive, face), counted from 0 in
   `.map` file order: the entity number (every entity, worldspawn first), the
   primitive number within the entity (brushes and patches alike, as the
   editor's Find Brush counts) and the face number (the face's position among
   the brush's faces as written). func_group brushes keep the func_group's
   entity number. Sides q3map2 removes, reorders or adds (bevels) do not shift
   or receive numbers. Keys order lexicographically.

   Face record. Each keyed face carries its key, its shader name as written on
   the face (with the `textures/` prefix, before indexed or terrain
   substitution) and its plane: q3map2's snapped unit normal n and distance d
   with n . p = d, in `.map` coordinates. In the face-key file it also carries
   the model-to-map offset: the translation from the BSP's model coordinates
   to `.map` coordinates, minus the sum of every shift -bsp applied to the
   face's brush. A brush entity's brushes are shifted by minus its origin-brush
   centre, so the offset is that centre (0 0 0 without an origin brush); a
   func_group's brushes, moved into worldspawn, end up shifted by its `origin`
   key, so the offset is minus that key.

   Fingerprints. Both files carry two 64-bit FNV-1a hashes: the map hash over
   the bytes of the source file q3map2 compiled (`.map`, or `.reg` for a
   region), and the geometry hash over each BSP draw surface in order: u32
   surface type, u32 vertex count, u32 index count, the vertices' xyz as
   float32, then the surface's u32 indexes, all little-endian. Flag bit 0
   (c_flagRegion) is set when the source was a region file; no other bit is
   defined.

   Face-key file layout (SRFM, version 1). Little-endian, every section
   4-byte aligned, ending exactly after its last section:
     1. header, 48 bytes: char[4] 'S','R','F','M'; u32 version, flags,
        surface count, triangle count, face count, shader count, string bytes;
        u64 map hash; u64 geometry hash;
     2. string table: string-bytes bytes, a multiple of 4, holding
        shader-count NUL-terminated non-empty names, then 0 to 3 zero bytes;
     3. face table, 44 bytes per face: u32 entity, primitive, face, shader
        index; float32 nx, ny, nz, d; float32 offset x, y, z;
     4. one u32 triangle count per BSP draw surface, in surface order, summing
        to the triangle count;
     5. one u32 face index per triangle, surfaces in order and triangle k of a
        surface at its indexes 3k..3k+2, c_noFace (0xFFFFFFFF) for none.

   Editor mapping file layout (SHEM, version 1). Little-endian, every section
   4-byte aligned, ending exactly after the last mask:
     1. header, 40 bytes: char[4] 'S','H','E','M'; u32 version, flags, shader
        count, face count, string bytes; u64 map hash; u64 geometry hash;
     2. string table, as in the face-key file;
     3. face table, 76 bytes per face: u32 entity, primitive, face, shader
        index; float32 nx, ny, nz, d; float32 u row ax, ay, az, aw; float32
        v row bx, by, bz, bw; u32 width, height; float32 texel size in map
        units;
     4. per face in table order: nine coefficient planes (L0, L1m1, L10, L11,
        L2m2, L2m1, L20, L21, L22), each width * height texels of three
        binary16 values (R, G, B), then one visibility plane of width * height
        binary16 values; texels row by row, x fastest (56 bytes per texel, so
        every face's block stays 4-byte aligned);
     5. per face in table order: width * height u8 mask values.

   Face texel frame. A `.map` point p on a face maps to texel coordinates
   u = ax px + ay py + az pz + aw, and v likewise with the v row. Texel (i, j)
   covers [i, i+1) x [j, j+1), its centre at (i + 0.5, j + 0.5). The texel size
   equals the luxel size of the bake lightmap the frame was taken from.

   Texel values and mask. Coefficients are the indirect bake's radiance SH in
   the side file's basis and units (q3map2_extension.h), visibility its
   cosine-weighted sky visibility in [0, 1]. A mask value is 1 for a covered
   texel holding a value and 0 otherwise. A mask-0 texel next to a mask-1 one
   (8-neighbourhood) holds the mean of its mask-1 neighbours; every other
   mask-0 texel is zero. The writer stores what it is given and does not
   check the border rule.

   Value encoding. Coefficients and visibility are IEEE 754 binary16, round to
   nearest even, subnormals kept, finite values clamped to +-65504, exactly as
   the side file encodes luxels. Plane, offset, rows and texel size are
   float32 stored as given.

   Version rule. Each reader accepts only its own magic and version 1, and
   rejects every other version with a message naming it. Any change to a
   layout or to what its values mean takes a new version.

   Writer refusals. Writers validate all input first and refuse, naming the
   field, value and index, with no file created: faces not in strictly
   ascending key order; a shader index out of range; an empty shader name or
   one holding NUL; a normal whose length differs from 1 by more than 1e-3;
   non-finite plane, offset or row values; a texel size that is non-finite or
   not above 0; a texture width or height of 0 or above 4096; coefficient,
   visibility or mask counts other than the texture needs; non-finite
   coefficients; visibility outside [0, 1]; a mask value other than 0 or 1; a
   triangle face index out of range; per-surface counts not summing to the
   triangle count; a face no triangle references; unknown flag bits; and any
   count that does not fit in a u32. An editor mapping file with no faces and
   no shaders is valid (40 bytes).

   Atomic write. Writers write `<path>.tmp` and rename it over the path. On
   failure they remove the temporary file and leave any earlier file
   untouched.

   Readers check every size the header implies against the file length with
   overflow-safe arithmetic before allocating, reject short or long files and
   anything the writer would refuse, and never abort, log or throw.

   This file is part of NetRadiant-custom, under the GNU General Public License
   version 2 or later.

   -------------------------------------------------------------------------------
 */

#pragma once

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace sheditormap
{

constexpr uint32_t c_version = 1;
constexpr uint32_t c_flagRegion = 1;
constexpr uint32_t c_knownFlags = c_flagRegion;
constexpr uint32_t c_noFace = 0xFFFFFFFFu;
constexpr uint32_t c_maxTextureSide = 4096;
constexpr int c_coeffsPerTexel = 27; // nine coefficients, three channels each

constexpr uint64_t c_srfmHeaderBytes = 48;
constexpr uint64_t c_srfmFaceBytes = 44;
constexpr uint64_t c_shemHeaderBytes = 40;
constexpr uint64_t c_shemFaceBytes = 76;
constexpr uint64_t c_shemTexelValueBytes = ( c_coeffsPerTexel + 1 ) * 2; // 56

struct FaceKey
{
	uint32_t entity = 0, primitive = 0, face = 0;
};

inline bool operator<( const FaceKey& a, const FaceKey& b ) {
	if ( a.entity != b.entity ) {
		return a.entity < b.entity;
	}
	if ( a.primitive != b.primitive ) {
		return a.primitive < b.primitive;
	}
	return a.face < b.face;
}
inline bool operator==( const FaceKey& a, const FaceKey& b ) {
	return a.entity == b.entity && a.primitive == b.primitive && a.face == b.face;
}
inline bool operator!=( const FaceKey& a, const FaceKey& b ) {
	return !( a == b );
}

// One face of the face-key file.
struct SRFMFace
{
	FaceKey key;
	uint32_t shader = 0;             // index into SRFMFile::shaders
	float plane[4] = { 0, 0, 1, 0 }; // nx, ny, nz, d in .map coordinates
	float offset[3] = { 0, 0, 0 };   // model-to-map translation
};

struct SRFMFile
{
	uint32_t flags = 0;
	uint64_t mapHash = 0;
	uint64_t geometryHash = 0;
	std::vector<std::string> shaders;
	std::vector<SRFMFace> faces;            // strictly ascending keys
	std::vector<uint32_t> surfaceTriangles; // one count per BSP draw surface
	std::vector<uint32_t> triangleFaces;    // one face index per triangle, or c_noFace
};

// One face of the editor mapping file.
struct SHEMFace
{
	FaceKey key;
	uint32_t shader = 0;             // index into SHEMFile::shaders
	float plane[4] = { 0, 0, 1, 0 }; // nx, ny, nz, d in .map coordinates
	float rowU[4] = { 0, 0, 0, 0 };  // u = rowU . (p, 1)
	float rowV[4] = { 0, 0, 0, 0 };  // v = rowV . (p, 1)
	uint32_t width = 0, height = 0;
	float texelSize = 0; // map units per texel
	// width * height * 27 values, texel-major as in the side file's pages:
	// coefficient k, channel c of texel j = y * width + x is
	// coeffs[( j * 9 + k ) * 3 + c].
	std::vector<float> coeffs;
	std::vector<float> visibility; // width * height, each in [0, 1]
	std::vector<uint8_t> mask;     // width * height, each 0 or 1
};

struct SHEMFile
{
	uint32_t flags = 0;
	uint64_t mapHash = 0;
	uint64_t geometryHash = 0;
	std::vector<std::string> shaders;
	std::vector<SHEMFace> faces; // strictly ascending keys
};

// --- binary16 codec (a copy of q3map2_extension.cpp's, checked bit for bit
//     by the test) ----------------------------------------------------------

namespace detail
{

inline uint32_t FloatBits( float value ) {
	uint32_t bits;
	std::memcpy( &bits, &value, 4 );
	return bits;
}
inline float BitsFloat( uint32_t bits ) {
	float value;
	std::memcpy( &value, &bits, 4 );
	return value;
}

} // namespace detail

// Rounds to nearest even, keeps subnormals and the sign of zero, and clamps
// finite values to +-65504.
inline uint16_t FloatToHalf( float value ) {
	if ( value > 65504.0f ) {
		value = 65504.0f;
	}
	else if ( value < -65504.0f ) {
		value = -65504.0f;
	}
	const uint32_t bits = detail::FloatBits( value );
	const uint16_t sign = static_cast<uint16_t>( ( bits >> 16 ) & 0x8000 );
	const uint32_t magnitude = bits & 0x7FFFFFFF;
	if ( magnitude > 0x7F800000 ) { // NaN; writers refuse it
		return sign | 0x7E00;
	}
	if ( magnitude >= 0x38800000 ) { // a normal half
		uint32_t rebiased = magnitude - 0x38000000;
		rebiased += 0x0FFF + ( ( rebiased >> 13 ) & 1 );
		return sign | static_cast<uint16_t>( rebiased >> 13 );
	}
	if ( magnitude <= 0x33000000 ) { // at most 2^-25
		return sign;
	}
	const uint32_t exponent = magnitude >> 23;
	const uint32_t significand = ( magnitude & 0x007FFFFF ) | 0x00800000;
	const uint32_t shift = 126 - exponent; // 14 to 24
	uint32_t units = significand >> shift;
	const uint32_t rest = significand & ( ( 1u << shift ) - 1 );
	const uint32_t half_unit = 1u << ( shift - 1 );
	if ( rest > half_unit || ( rest == half_unit && ( units & 1 ) ) ) {
		++units;
	}
	return sign | static_cast<uint16_t>( units );
}

// Exact.
inline float HalfToFloat( uint16_t bits ) {
	const uint32_t sign = static_cast<uint32_t>( bits & 0x8000 ) << 16;
	const uint32_t exponent = ( bits >> 10 ) & 0x1F;
	const uint32_t mantissa = bits & 0x3FF;
	if ( exponent == 0 ) {
		const float magnitude = std::ldexp( static_cast<float>( mantissa ), -24 );
		return detail::BitsFloat( detail::FloatBits( magnitude ) | sign );
	}
	if ( exponent == 31 ) {
		return detail::BitsFloat( sign | 0x7F800000 | ( mantissa << 13 ) );
	}
	return detail::BitsFloat( sign | ( ( exponent + 112 ) << 23 ) | ( mantissa << 13 ) );
}

// --- Fingerprints ---------------------------------------------------------

// FNV-1a 64, fed little-endian.
class Fnv1a64
{
	uint64_t m_hash = 0xcbf29ce484222325ull;

public:
	void bytes( const void* data, size_t count ) {
		const uint8_t* p = static_cast<const uint8_t*>( data );
		for ( size_t i = 0; i < count; ++i ) {
			m_hash ^= p[i];
			m_hash *= 0x100000001b3ull;
		}
	}
	void u32( uint32_t value ) {
		const uint8_t le[4] = { uint8_t( value ), uint8_t( value >> 8 ), uint8_t( value >> 16 ), uint8_t( value >> 24 ) };
		bytes( le, 4 );
	}
	void f32( float value ) {
		u32( detail::FloatBits( value ) );
	}
	uint64_t value() const {
		return m_hash;
	}
};

inline uint64_t HashBytes( const void* data, size_t count ) {
	Fnv1a64 hash;
	hash.bytes( data, count );
	return hash.value();
}

// Adds one BSP draw surface to a geometry hash. `firstXyz` points at vertex
// 0's x, y, z (three floats); vertex v's start `strideBytes` further on per
// vertex.
inline void HashSurface( Fnv1a64& hash, uint32_t surfaceType,
                         const void* firstXyz, uint32_t numVerts, size_t strideBytes,
                         const int* indexes, uint32_t numIndexes ) {
	hash.u32( surfaceType );
	hash.u32( numVerts );
	hash.u32( numIndexes );
	const uint8_t* base = static_cast<const uint8_t*>( firstXyz );
	for ( uint32_t v = 0; v < numVerts; ++v ) {
		float xyz[3];
		std::memcpy( xyz, base + v * strideBytes, sizeof( xyz ) );
		hash.f32( xyz[0] );
		hash.f32( xyz[1] );
		hash.f32( xyz[2] );
	}
	for ( uint32_t i = 0; i < numIndexes; ++i ) {
		hash.u32( static_cast<uint32_t>( indexes[i] ) );
	}
}

namespace detail
{

inline void SetError( std::string* error, const std::string& message ) {
	if ( error != nullptr ) {
		*error = message;
	}
}

inline std::string Num( double value ) {
	char buffer[32];
	std::snprintf( buffer, sizeof( buffer ), "%g", value );
	return buffer;
}

inline std::string Str( uint64_t value ) {
	return std::to_string( value );
}

inline std::string KeyStr( const FaceKey& key ) {
	return "(" + Str( key.entity ) + ", " + Str( key.primitive ) + ", " + Str( key.face ) + ")";
}

inline bool ReadWholeFile( const char* path, std::vector<uint8_t>& bytes, std::string* error ) {
	std::FILE* file = std::fopen( path, "rb" );
	if ( file == nullptr ) {
		SetError( error, std::string( "cannot open " ) + path + ": " + std::strerror( errno ) );
		return false;
	}
	std::error_code ec;
	const uintmax_t size = std::filesystem::file_size( path, ec );
	bool ok = !ec;
	if ( ok ) {
		bytes.resize( static_cast<size_t>( size ) );
		ok = bytes.empty() || std::fread( bytes.data(), 1, bytes.size(), file ) == bytes.size();
	}
	std::fclose( file );
	if ( !ok ) {
		SetError( error, std::string( "cannot read " ) + path + ( ec ? ": " + ec.message() : std::string() ) );
	}
	return ok;
}

inline void RemoveQuietly( const std::filesystem::path& path ) {
	std::error_code ec;
	std::filesystem::remove( path, ec );
}

// Writes `bytes` to "<path>.tmp" and renames it over `path`.
inline bool WriteAtomically( const std::vector<uint8_t>& bytes, const char* path, std::string* error ) {
	const std::filesystem::path target( path );
	std::filesystem::path tmp = target;
	tmp += ".tmp";
	std::FILE* file = std::fopen( tmp.string().c_str(), "wb" );
	if ( file == nullptr ) {
		SetError( error, "cannot create " + tmp.string() + " for " + path + ": " + std::strerror( errno ) );
		return false;
	}
	const bool written = bytes.empty() || std::fwrite( bytes.data(), 1, bytes.size(), file ) == bytes.size();
	const bool closed = std::fclose( file ) == 0;
	if ( !written || !closed ) {
		SetError( error, "cannot write " + tmp.string() + " for " + path + ": " + std::strerror( errno ) );
		RemoveQuietly( tmp );
		return false;
	}
	std::error_code ec;
	std::filesystem::rename( tmp, target, ec );
	if ( ec ) {
		SetError( error, "cannot rename " + tmp.string() + " to " + path + ": " + ec.message() );
		RemoveQuietly( tmp );
		return false;
	}
	return true;
}

inline void PutU32( uint32_t value, std::vector<uint8_t>& out ) {
	out.push_back( uint8_t( value ) );
	out.push_back( uint8_t( value >> 8 ) );
	out.push_back( uint8_t( value >> 16 ) );
	out.push_back( uint8_t( value >> 24 ) );
}
inline void PutU16( uint16_t value, std::vector<uint8_t>& out ) {
	out.push_back( uint8_t( value ) );
	out.push_back( uint8_t( value >> 8 ) );
}
inline void PutU64( uint64_t value, std::vector<uint8_t>& out ) {
	PutU32( uint32_t( value ), out );
	PutU32( uint32_t( value >> 32 ), out );
}
inline void PutF32( float value, std::vector<uint8_t>& out ) {
	PutU32( FloatBits( value ), out );
}

// Reads little-endian values; callers have checked that the bytes exist.
class ByteReader
{
	const std::vector<uint8_t>& m_bytes;
	size_t m_pos = 0;

public:
	explicit ByteReader( const std::vector<uint8_t>& bytes ) : m_bytes( bytes ) {
	}
	size_t pos() const {
		return m_pos;
	}
	void seek( size_t pos ) {
		m_pos = pos;
	}
	uint8_t u8() {
		return m_bytes[m_pos++];
	}
	uint16_t u16() {
		const uint16_t value = static_cast<uint16_t>( m_bytes[m_pos] | ( m_bytes[m_pos + 1] << 8 ) );
		m_pos += 2;
		return value;
	}
	uint32_t u32() {
		uint32_t value = 0;
		for ( int i = 0; i < 4; ++i ) {
			value |= static_cast<uint32_t>( m_bytes[m_pos + i] ) << ( 8 * i );
		}
		m_pos += 4;
		return value;
	}
	uint64_t u64() {
		const uint64_t low = u32();
		return low | ( static_cast<uint64_t>( u32() ) << 32 );
	}
	float f32() {
		return BitsFloat( u32() );
	}
};

// The string table's size: the names with their NULs, padded to 4.
inline uint64_t StringTableBytes( const std::vector<std::string>& names ) {
	uint64_t size = 0;
	for ( const std::string& name : names ) {
		size += name.size() + 1;
	}
	return ( size + 3 ) & ~uint64_t( 3 );
}

inline std::string ShaderProblem( const std::vector<std::string>& shaders ) {
	if ( shaders.size() > 0xFFFFFFFFull ) {
		return "shader count " + Str( shaders.size() ) + " does not fit in a u32";
	}
	for ( size_t s = 0; s < shaders.size(); ++s ) {
		if ( shaders[s].empty() ) {
			return "shaders[" + Str( s ) + "] is empty";
		}
		if ( shaders[s].find( '\0' ) != std::string::npos ) {
			return "shaders[" + Str( s ) + "] holds a NUL";
		}
	}
	if ( StringTableBytes( shaders ) > 0xFFFFFFFFull ) {
		return "string table of " + Str( StringTableBytes( shaders ) ) + " bytes does not fit in a u32";
	}
	return {};
}

// Checks the parts of a face record both files share.
inline std::string FaceRecordProblem( const char* table, size_t f, const FaceKey& key, const FaceKey* previous,
                                      uint32_t shader, size_t shaderCount, const float plane[4] ) {
	const std::string where = std::string( table ) + "[" + Str( f ) + "]";
	if ( previous != nullptr && !( *previous < key ) ) {
		return where + " key " + KeyStr( key ) + " does not follow " + KeyStr( *previous ) + " in strictly ascending order";
	}
	if ( shader >= shaderCount ) {
		return where + " shader index " + Str( shader ) + " is out of range (" + Str( shaderCount ) + " shaders)";
	}
	for ( int i = 0; i < 4; ++i ) {
		if ( !std::isfinite( plane[i] ) ) {
			return where + " plane[" + Str( i ) + "] is " + Num( plane[i] ) + ", not finite";
		}
	}
	const double length = std::sqrt( double( plane[0] ) * plane[0] + double( plane[1] ) * plane[1] + double( plane[2] ) * plane[2] );
	if ( std::fabs( length - 1.0 ) > 1e-3 ) {
		return where + " normal length " + Num( length ) + " differs from 1 by more than 1e-3";
	}
	return {};
}

inline void PutStrings( const std::vector<std::string>& shaders, std::vector<uint8_t>& out ) {
	const size_t start = out.size();
	for ( const std::string& name : shaders ) {
		out.insert( out.end(), name.begin(), name.end() );
		out.push_back( 0 );
	}
	while ( ( out.size() - start ) % 4 != 0 ) {
		out.push_back( 0 );
	}
}

// Reads the string table at the reader's position. `count` names in `bytes`.
inline bool GetStrings( const std::vector<uint8_t>& file, size_t start, uint32_t count, uint32_t bytes,
                        std::vector<std::string>& names, std::string* error ) {
	if ( bytes % 4 != 0 ) {
		SetError( error, "string bytes " + Str( bytes ) + " is not a multiple of 4" );
		return false;
	}
	if ( count > bytes / 2 ) { // each name takes at least two bytes
		SetError( error, "string table of " + Str( bytes ) + " bytes cannot hold " + Str( count ) + " names" );
		return false;
	}
	names.clear();
	names.reserve( count );
	size_t pos = start;
	const size_t end = start + bytes;
	for ( uint32_t s = 0; s < count; ++s ) {
		const size_t first = pos;
		while ( pos < end && file[pos] != 0 ) {
			++pos;
		}
		if ( pos == end ) {
			SetError( error, "shader name " + Str( s ) + " has no NUL within the string table" );
			return false;
		}
		if ( pos == first ) {
			SetError( error, "shader name " + Str( s ) + " is empty" );
			return false;
		}
		names.emplace_back( reinterpret_cast<const char*>( file.data() + first ), pos - first );
		++pos;
	}
	if ( end - pos > 3 ) {
		SetError( error, "string table has " + Str( end - pos ) + " bytes after its names; at most 3 bytes of padding are allowed" );
		return false;
	}
	for ( ; pos < end; ++pos ) {
		if ( file[pos] != 0 ) {
			SetError( error, "string table padding byte at offset " + Str( pos ) + " is " + Str( file[pos] ) + ", not 0" );
			return false;
		}
	}
	return true;
}

inline bool CheckHeader( const std::vector<uint8_t>& file, const char magic[4], uint64_t headerBytes, std::string* error ) {
	if ( file.size() < 8 ) {
		SetError( error, "file of " + Str( file.size() ) + " bytes is shorter than its magic and version" );
		return false;
	}
	if ( std::memcmp( file.data(), magic, 4 ) != 0 ) {
		SetError( error, std::string( "wrong magic; expected " ) + std::string( magic, 4 ) );
		return false;
	}
	ByteReader reader( file );
	reader.seek( 4 );
	const uint32_t version = reader.u32();
	if ( version != c_version ) {
		SetError( error, "version " + Str( version ) + " is not supported; only version 1 is supported" );
		return false;
	}
	if ( file.size() < headerBytes ) {
		SetError( error, "file of " + Str( file.size() ) + " bytes is shorter than its " + Str( headerBytes ) + "-byte header" );
		return false;
	}
	return true;
}

inline std::string SizeMismatch( uint64_t expected, uint64_t actual ) {
	return "file size is " + Str( actual ) + " bytes; the header implies " + Str( expected );
}

} // namespace detail

// --- Face-key file --------------------------------------------------------

// Returns an empty string when `file` may be written.
inline std::string SRFMProblem( const SRFMFile& file ) {
	using namespace detail;
	if ( ( file.flags & ~c_knownFlags ) != 0 ) {
		return "flags " + Str( file.flags ) + " hold unknown bits";
	}
	if ( std::string problem = ShaderProblem( file.shaders ); !problem.empty() ) {
		return problem;
	}
	if ( file.faces.size() > 0xFFFFFFFFull || file.surfaceTriangles.size() > 0xFFFFFFFFull || file.triangleFaces.size() > 0xFFFFFFFFull ) {
		return "a face, surface or triangle count does not fit in a u32";
	}
	for ( size_t f = 0; f < file.faces.size(); ++f ) {
		const SRFMFace& face = file.faces[f];
		if ( std::string problem = FaceRecordProblem( "faces", f, face.key, f > 0 ? &file.faces[f - 1].key : nullptr,
		                                              face.shader, file.shaders.size(), face.plane );
		     !problem.empty() ) {
			return problem;
		}
		for ( int i = 0; i < 3; ++i ) {
			if ( !std::isfinite( face.offset[i] ) ) {
				return "faces[" + Str( f ) + "] offset[" + Str( i ) + "] is " + Num( face.offset[i] ) + ", not finite";
			}
		}
	}
	uint64_t sum = 0;
	for ( uint32_t count : file.surfaceTriangles ) {
		sum += count;
	}
	if ( sum != file.triangleFaces.size() ) {
		return "per-surface triangle counts sum to " + Str( sum ) + ", not the triangle count " + Str( file.triangleFaces.size() );
	}
	std::vector<uint8_t> referenced( file.faces.size(), 0 );
	for ( size_t t = 0; t < file.triangleFaces.size(); ++t ) {
		const uint32_t f = file.triangleFaces[t];
		if ( f == c_noFace ) {
			continue;
		}
		if ( f >= file.faces.size() ) {
			return "triangleFaces[" + Str( t ) + "] face index " + Str( f ) + " is out of range (" + Str( file.faces.size() ) + " faces)";
		}
		referenced[f] = 1;
	}
	for ( size_t f = 0; f < referenced.size(); ++f ) {
		if ( !referenced[f] ) {
			return "faces[" + Str( f ) + "] key " + KeyStr( file.faces[f].key ) + " is referenced by no triangle";
		}
	}
	return {};
}

inline std::vector<uint8_t> SerializeSRFM( const SRFMFile& file ) {
	using namespace detail;
	std::vector<uint8_t> out;
	out.insert( out.end(), { 'S', 'R', 'F', 'M' } );
	PutU32( c_version, out );
	PutU32( file.flags, out );
	PutU32( uint32_t( file.surfaceTriangles.size() ), out );
	PutU32( uint32_t( file.triangleFaces.size() ), out );
	PutU32( uint32_t( file.faces.size() ), out );
	PutU32( uint32_t( file.shaders.size() ), out );
	PutU32( uint32_t( StringTableBytes( file.shaders ) ), out );
	PutU64( file.mapHash, out );
	PutU64( file.geometryHash, out );
	PutStrings( file.shaders, out );
	for ( const SRFMFace& face : file.faces ) {
		PutU32( face.key.entity, out );
		PutU32( face.key.primitive, out );
		PutU32( face.key.face, out );
		PutU32( face.shader, out );
		for ( float value : face.plane ) {
			PutF32( value, out );
		}
		for ( float value : face.offset ) {
			PutF32( value, out );
		}
	}
	for ( uint32_t count : file.surfaceTriangles ) {
		PutU32( count, out );
	}
	for ( uint32_t f : file.triangleFaces ) {
		PutU32( f, out );
	}
	return out;
}

// Validates, then writes atomically. On refusal or I/O failure returns false
// with a message in `*error`; a refusal creates no file.
inline bool SaveSRFM( const SRFMFile& file, const char* path, std::string* error ) {
	if ( std::string problem = SRFMProblem( file ); !problem.empty() ) {
		detail::SetError( error, "invalid face-key file: " + problem );
		return false;
	}
	return detail::WriteAtomically( SerializeSRFM( file ), path, error );
}

inline std::optional<SRFMFile> ParseSRFM( const std::vector<uint8_t>& bytes, std::string* error ) {
	using namespace detail;
	if ( !CheckHeader( bytes, "SRFM", c_srfmHeaderBytes, error ) ) {
		return std::nullopt;
	}
	ByteReader reader( bytes );
	reader.seek( 8 );
	SRFMFile file;
	file.flags = reader.u32();
	const uint32_t surfaceCount = reader.u32();
	const uint32_t triangleCount = reader.u32();
	const uint32_t faceCount = reader.u32();
	const uint32_t shaderCount = reader.u32();
	const uint32_t stringBytes = reader.u32();
	file.mapHash = reader.u64();
	file.geometryHash = reader.u64();
	const uint64_t expected = c_srfmHeaderBytes + uint64_t( stringBytes ) + c_srfmFaceBytes * faceCount
	                        + 4 * uint64_t( surfaceCount ) + 4 * uint64_t( triangleCount );
	if ( expected != bytes.size() ) {
		SetError( error, SizeMismatch( expected, bytes.size() ) );
		return std::nullopt;
	}
	if ( !GetStrings( bytes, c_srfmHeaderBytes, shaderCount, stringBytes, file.shaders, error ) ) {
		return std::nullopt;
	}
	reader.seek( size_t( c_srfmHeaderBytes + stringBytes ) );
	file.faces.resize( faceCount );
	for ( SRFMFace& face : file.faces ) {
		face.key.entity = reader.u32();
		face.key.primitive = reader.u32();
		face.key.face = reader.u32();
		face.shader = reader.u32();
		for ( float& value : face.plane ) {
			value = reader.f32();
		}
		for ( float& value : face.offset ) {
			value = reader.f32();
		}
	}
	file.surfaceTriangles.resize( surfaceCount );
	for ( uint32_t& count : file.surfaceTriangles ) {
		count = reader.u32();
	}
	file.triangleFaces.resize( triangleCount );
	for ( uint32_t& f : file.triangleFaces ) {
		f = reader.u32();
	}
	if ( std::string problem = SRFMProblem( file ); !problem.empty() ) {
		SetError( error, "invalid face-key file: " + problem );
		return std::nullopt;
	}
	return file;
}

inline std::optional<SRFMFile> LoadSRFM( const char* path, std::string* error ) {
	std::vector<uint8_t> bytes;
	if ( !detail::ReadWholeFile( path, bytes, error ) ) {
		return std::nullopt;
	}
	return ParseSRFM( bytes, error );
}

// --- Editor mapping file --------------------------------------------------

inline std::string SHEMProblem( const SHEMFile& file ) {
	using namespace detail;
	if ( ( file.flags & ~c_knownFlags ) != 0 ) {
		return "flags " + Str( file.flags ) + " hold unknown bits";
	}
	if ( std::string problem = ShaderProblem( file.shaders ); !problem.empty() ) {
		return problem;
	}
	if ( file.faces.size() > 0xFFFFFFFFull ) {
		return "face count " + Str( file.faces.size() ) + " does not fit in a u32";
	}
	for ( size_t f = 0; f < file.faces.size(); ++f ) {
		const SHEMFace& face = file.faces[f];
		const std::string where = "faces[" + Str( f ) + "]";
		if ( std::string problem = FaceRecordProblem( "faces", f, face.key, f > 0 ? &file.faces[f - 1].key : nullptr,
		                                              face.shader, file.shaders.size(), face.plane );
		     !problem.empty() ) {
			return problem;
		}
		for ( int i = 0; i < 4; ++i ) {
			if ( !std::isfinite( face.rowU[i] ) ) {
				return where + " rowU[" + Str( i ) + "] is " + Num( face.rowU[i] ) + ", not finite";
			}
			if ( !std::isfinite( face.rowV[i] ) ) {
				return where + " rowV[" + Str( i ) + "] is " + Num( face.rowV[i] ) + ", not finite";
			}
		}
		if ( !std::isfinite( face.texelSize ) || !( face.texelSize > 0 ) ) {
			return where + " texel size " + Num( face.texelSize ) + " is not a finite value above 0";
		}
		if ( face.width == 0 || face.width > c_maxTextureSide ) {
			return where + " width " + Str( face.width ) + " is outside 1.." + Str( c_maxTextureSide );
		}
		if ( face.height == 0 || face.height > c_maxTextureSide ) {
			return where + " height " + Str( face.height ) + " is outside 1.." + Str( c_maxTextureSide );
		}
		const size_t texels = size_t( face.width ) * face.height;
		if ( face.coeffs.size() != texels * c_coeffsPerTexel ) {
			return where + " has " + Str( face.coeffs.size() ) + " coefficients; " + Str( texels * c_coeffsPerTexel ) + " expected";
		}
		if ( face.visibility.size() != texels ) {
			return where + " has " + Str( face.visibility.size() ) + " visibility values; " + Str( texels ) + " expected";
		}
		if ( face.mask.size() != texels ) {
			return where + " has " + Str( face.mask.size() ) + " mask values; " + Str( texels ) + " expected";
		}
		for ( size_t i = 0; i < face.coeffs.size(); ++i ) {
			if ( !std::isfinite( face.coeffs[i] ) ) {
				return where + " coefficient " + Str( i ) + " is " + Num( face.coeffs[i] ) + ", not finite";
			}
		}
		for ( size_t j = 0; j < texels; ++j ) {
			if ( !( face.visibility[j] >= 0.0f && face.visibility[j] <= 1.0f ) ) {
				return where + " visibility of texel " + Str( j ) + " is " + Num( face.visibility[j] ) + ", outside [0, 1]";
			}
			if ( face.mask[j] > 1 ) {
				return where + " mask of texel " + Str( j ) + " is " + Str( face.mask[j] ) + ", not 0 or 1";
			}
		}
	}
	return {};
}

inline std::vector<uint8_t> SerializeSHEM( const SHEMFile& file ) {
	using namespace detail;
	std::vector<uint8_t> out;
	out.insert( out.end(), { 'S', 'H', 'E', 'M' } );
	PutU32( c_version, out );
	PutU32( file.flags, out );
	PutU32( uint32_t( file.shaders.size() ), out );
	PutU32( uint32_t( file.faces.size() ), out );
	PutU32( uint32_t( StringTableBytes( file.shaders ) ), out );
	PutU64( file.mapHash, out );
	PutU64( file.geometryHash, out );
	PutStrings( file.shaders, out );
	for ( const SHEMFace& face : file.faces ) {
		PutU32( face.key.entity, out );
		PutU32( face.key.primitive, out );
		PutU32( face.key.face, out );
		PutU32( face.shader, out );
		for ( float value : face.plane ) {
			PutF32( value, out );
		}
		for ( float value : face.rowU ) {
			PutF32( value, out );
		}
		for ( float value : face.rowV ) {
			PutF32( value, out );
		}
		PutU32( face.width, out );
		PutU32( face.height, out );
		PutF32( face.texelSize, out );
	}
	for ( const SHEMFace& face : file.faces ) {
		const size_t texels = size_t( face.width ) * face.height;
		for ( int k = 0; k < 9; ++k ) {
			for ( size_t j = 0; j < texels; ++j ) {
				for ( int c = 0; c < 3; ++c ) {
					PutU16( FloatToHalf( face.coeffs[( j * 9 + k ) * 3 + c] ), out );
				}
			}
		}
		for ( float value : face.visibility ) {
			PutU16( FloatToHalf( value ), out );
		}
	}
	for ( const SHEMFace& face : file.faces ) {
		out.insert( out.end(), face.mask.begin(), face.mask.end() );
	}
	return out;
}

inline bool SaveSHEM( const SHEMFile& file, const char* path, std::string* error ) {
	if ( std::string problem = SHEMProblem( file ); !problem.empty() ) {
		detail::SetError( error, "invalid editor mapping file: " + problem );
		return false;
	}
	return detail::WriteAtomically( SerializeSHEM( file ), path, error );
}

inline std::optional<SHEMFile> ParseSHEM( const std::vector<uint8_t>& bytes, std::string* error ) {
	using namespace detail;
	if ( !CheckHeader( bytes, "SHEM", c_shemHeaderBytes, error ) ) {
		return std::nullopt;
	}
	ByteReader reader( bytes );
	reader.seek( 8 );
	SHEMFile file;
	file.flags = reader.u32();
	const uint32_t shaderCount = reader.u32();
	const uint32_t faceCount = reader.u32();
	const uint32_t stringBytes = reader.u32();
	file.mapHash = reader.u64();
	file.geometryHash = reader.u64();
	const uint64_t tableEnd = c_shemHeaderBytes + uint64_t( stringBytes ) + c_shemFaceBytes * faceCount;
	if ( tableEnd > bytes.size() ) {
		SetError( error, "file of " + Str( bytes.size() ) + " bytes is shorter than its header, string table and face table (" + Str( tableEnd ) + " bytes)" );
		return std::nullopt;
	}
	// Walk the face table's sizes before allocating any texel storage. Each
	// side is at most 4096, so a face adds at most 57 * 2^24 bytes and the sum
	// over 2^32 faces fits in a u64.
	uint64_t expected = tableEnd;
	for ( uint32_t f = 0; f < faceCount; ++f ) {
		reader.seek( size_t( c_shemHeaderBytes + stringBytes + c_shemFaceBytes * f + 64 ) );
		const uint32_t width = reader.u32();
		const uint32_t height = reader.u32();
		if ( width == 0 || width > c_maxTextureSide || height == 0 || height > c_maxTextureSide ) {
			SetError( error, "faces[" + Str( f ) + "] size " + Str( width ) + " x " + Str( height ) + " is outside 1.." + Str( c_maxTextureSide ) );
			return std::nullopt;
		}
		expected += ( c_shemTexelValueBytes + 1 ) * uint64_t( width ) * height;
	}
	if ( expected != bytes.size() ) {
		SetError( error, SizeMismatch( expected, bytes.size() ) );
		return std::nullopt;
	}
	if ( !GetStrings( bytes, c_shemHeaderBytes, shaderCount, stringBytes, file.shaders, error ) ) {
		return std::nullopt;
	}
	reader.seek( size_t( c_shemHeaderBytes + stringBytes ) );
	file.faces.resize( faceCount );
	for ( SHEMFace& face : file.faces ) {
		face.key.entity = reader.u32();
		face.key.primitive = reader.u32();
		face.key.face = reader.u32();
		face.shader = reader.u32();
		for ( float& value : face.plane ) {
			value = reader.f32();
		}
		for ( float& value : face.rowU ) {
			value = reader.f32();
		}
		for ( float& value : face.rowV ) {
			value = reader.f32();
		}
		face.width = reader.u32();
		face.height = reader.u32();
		face.texelSize = reader.f32();
	}
	for ( size_t f = 0; f < file.faces.size(); ++f ) {
		SHEMFace& face = file.faces[f];
		const size_t texels = size_t( face.width ) * face.height;
		face.coeffs.resize( texels * c_coeffsPerTexel );
		for ( int k = 0; k < 9; ++k ) {
			for ( size_t j = 0; j < texels; ++j ) {
				for ( int c = 0; c < 3; ++c ) {
					const uint16_t bits = reader.u16();
					if ( ( bits & 0x7C00 ) == 0x7C00 ) {
						SetError( error, "faces[" + Str( f ) + "] coefficient " + Str( k ) + " of texel " + Str( j ) + " is not finite" );
						return std::nullopt;
					}
					face.coeffs[( j * 9 + k ) * 3 + c] = HalfToFloat( bits );
				}
			}
		}
		face.visibility.resize( texels );
		for ( float& value : face.visibility ) {
			value = HalfToFloat( reader.u16() );
		}
	}
	for ( SHEMFace& face : file.faces ) {
		face.mask.resize( size_t( face.width ) * face.height );
		for ( uint8_t& value : face.mask ) {
			value = reader.u8();
		}
	}
	if ( std::string problem = SHEMProblem( file ); !problem.empty() ) {
		SetError( error, "invalid editor mapping file: " + problem );
		return std::nullopt;
	}
	return file;
}

inline std::optional<SHEMFile> LoadSHEM( const char* path, std::string* error ) {
	std::vector<uint8_t> bytes;
	if ( !detail::ReadWholeFile( path, bytes, error ) ) {
		return std::nullopt;
	}
	return ParseSHEM( bytes, error );
}

// --- Texel frame helpers --------------------------------------------------

// The texel coordinates of `.map` point p.
inline void PointToTexel( const SHEMFace& face, const double p[3], double& u, double& v ) {
	u = face.rowU[0] * p[0] + face.rowU[1] * p[1] + face.rowU[2] * p[2] + face.rowU[3];
	v = face.rowV[0] * p[0] + face.rowV[1] * p[1] + face.rowV[2] * p[2] + face.rowV[3];
}

// The `.map` point on the face's plane with texel coordinates (u, v): the
// solution of rowU . p = u - aw, rowV . p = v - bw, n . p = d. Returns false
// when the rows and normal are degenerate.
inline bool TexelToPoint( const SHEMFace& face, double u, double v, double p[3] ) {
	const double m[3][3] = {
		{ face.rowU[0], face.rowU[1], face.rowU[2] },
		{ face.rowV[0], face.rowV[1], face.rowV[2] },
		{ face.plane[0], face.plane[1], face.plane[2] },
	};
	const double r[3] = { u - face.rowU[3], v - face.rowV[3], face.plane[3] };
	const double det = m[0][0] * ( m[1][1] * m[2][2] - m[1][2] * m[2][1] )
	                 - m[0][1] * ( m[1][0] * m[2][2] - m[1][2] * m[2][0] )
	                 + m[0][2] * ( m[1][0] * m[2][1] - m[1][1] * m[2][0] );
	if ( !( std::fabs( det ) > 1e-12 ) ) {
		return false;
	}
	for ( int col = 0; col < 3; ++col ) {
		double a[3][3];
		for ( int i = 0; i < 3; ++i ) {
			for ( int j = 0; j < 3; ++j ) {
				a[i][j] = j == col ? r[i] : m[i][j];
			}
		}
		p[col] = ( a[0][0] * ( a[1][1] * a[2][2] - a[1][2] * a[2][1] )
		           - a[0][1] * ( a[1][0] * a[2][2] - a[1][2] * a[2][0] )
		           + a[0][2] * ( a[1][0] * a[2][1] - a[1][1] * a[2][0] ) )
		       / det;
	}
	return true;
}

} // namespace sheditormap
