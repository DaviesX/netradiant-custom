/* -------------------------------------------------------------------------------

   Tests for libs/sheditormap.h (openspec change q3map2-editor-mapping), run by
   `make test-sh-editor-map`. The test links q3map2_extension.o only to check
   that the header's binary16 codec gives the side file's bits.

   This file is part of NetRadiant-custom, under the GNU General Public License
   version 2 or later.

   ------------------------------------------------------------------------------- */

#include "sheditormap.h"

#include "../tools/quake3/q3map2/q3map2_extension.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace sheditormap;

namespace
{

int g_failures = 0;
int g_checks = 0;
const char* g_test = "";
fs::path g_dir;

void Report( bool ok, const char* file, int line, const std::string& what ) {
	++g_checks;
	if ( !ok ) {
		++g_failures;
		std::fprintf( stderr, "%s:%d: [%s] check failed: %s\n", file, line, g_test, what.c_str() );
	}
}

#define CHECK( cond ) Report( ( cond ), __FILE__, __LINE__, #cond )
#define CHECK_CONTAINS( text, part ) \
	Report( std::string( text ).find( part ) != std::string::npos, __FILE__, __LINE__, \
	        std::string( "\"" ) + ( text ) + "\" contains \"" + ( part ) + "\"" )

std::string P( const char* name ) {
	return ( g_dir / name ).string();
}

std::vector<uint8_t> ReadBytes( const std::string& path ) {
	std::vector<uint8_t> bytes;
	std::FILE* file = std::fopen( path.c_str(), "rb" );
	if ( file == nullptr ) {
		return bytes;
	}
	int c;
	while ( ( c = std::fgetc( file ) ) != EOF ) {
		bytes.push_back( uint8_t( c ) );
	}
	std::fclose( file );
	return bytes;
}

void WriteBytes( const std::string& path, const std::vector<uint8_t>& bytes ) {
	std::FILE* file = std::fopen( path.c_str(), "wb" );
	if ( !bytes.empty() ) {
		std::fwrite( bytes.data(), 1, bytes.size(), file );
	}
	std::fclose( file );
}

size_t FileCount() {
	size_t count = 0;
	std::error_code ec;
	for ( auto it = fs::directory_iterator( g_dir, ec ); it != fs::directory_iterator(); it.increment( ec ) ) {
		++count;
	}
	return count;
}

// Byte builders for the golden files, written independently of the header.
struct Bytes
{
	std::vector<uint8_t> b;
	Bytes& raw( std::initializer_list<uint8_t> values ) {
		b.insert( b.end(), values );
		return *this;
	}
	Bytes& u32( uint32_t v ) {
		return raw( { uint8_t( v & 0xFF ), uint8_t( ( v >> 8 ) & 0xFF ), uint8_t( ( v >> 16 ) & 0xFF ), uint8_t( v >> 24 ) } );
	}
	Bytes& u64( uint64_t v ) {
		return u32( uint32_t( v & 0xFFFFFFFF ) ).u32( uint32_t( v >> 32 ) );
	}
	Bytes& f32( float v ) {
		uint32_t bits;
		std::memcpy( &bits, &v, 4 );
		return u32( bits );
	}
	Bytes& u16( uint16_t v ) {
		return raw( { uint8_t( v & 0xFF ), uint8_t( v >> 8 ) } );
	}
	Bytes& str( const char* s ) {
		for ( ; *s; ++s ) {
			b.push_back( uint8_t( *s ) );
		}
		return *this;
	}
};

// --- Fixtures ---------------------------------------------------------------

SRFMFile SmallSRFM() {
	SRFMFile file;
	file.flags = c_flagRegion;
	file.mapHash = 0x0102030405060708ull;
	file.geometryHash = 0x1112131415161718ull;
	file.shaders = { "textures/a/b" }; // 12 chars + NUL = 13, padded to 16
	SRFMFace f0;
	f0.key = { 0, 1, 2 };
	f0.shader = 0;
	f0.plane[0] = 0;
	f0.plane[1] = 0;
	f0.plane[2] = 1;
	f0.plane[3] = 64;
	SRFMFace f1;
	f1.key = { 3, 0, 5 };
	f1.shader = 0;
	f1.plane[0] = -1;
	f1.plane[1] = 0;
	f1.plane[2] = 0;
	f1.plane[3] = -512;
	f1.offset[0] = 16;
	f1.offset[1] = -8;
	f1.offset[2] = 0.5f;
	file.faces = { f0, f1 };
	file.surfaceTriangles = { 2, 1 };
	file.triangleFaces = { 0, c_noFace, 1 };
	return file;
}

SHEMFace TexturedFace( FaceKey key, uint32_t w, uint32_t h, float base ) {
	SHEMFace face;
	face.key = key;
	face.shader = 0;
	face.plane[0] = 0;
	face.plane[1] = 0;
	face.plane[2] = 1;
	face.plane[3] = 0;
	face.rowU[0] = 0.0625f;
	face.rowU[3] = 0.5f;
	face.rowV[1] = 0.0625f;
	face.rowV[3] = 0.5f;
	face.width = w;
	face.height = h;
	face.texelSize = 16;
	const size_t texels = size_t( w ) * h;
	face.coeffs.resize( texels * 27 );
	for ( size_t i = 0; i < face.coeffs.size(); ++i ) {
		face.coeffs[i] = base + 0.25f * float( i % 7 ) - 0.5f * float( i % 3 );
	}
	face.visibility.resize( texels );
	face.mask.resize( texels );
	for ( size_t j = 0; j < texels; ++j ) {
		face.visibility[j] = float( j % 5 ) / 4.0f;
		face.mask[j] = uint8_t( j % 2 );
	}
	return face;
}

SHEMFile SmallSHEM() {
	SHEMFile file;
	file.mapHash = 0xA1A2A3A4A5A6A7A8ull;
	file.geometryHash = 0xB1B2B3B4B5B6B7B8ull;
	file.shaders = { "textures/x" };
	file.faces = { TexturedFace( { 0, 0, 0 }, 3, 2, 1.0f ), TexturedFace( { 0, 0, 4 }, 1, 1, -2.0f ) };
	return file;
}

// --- Tests ------------------------------------------------------------------

void TestSRFMGoldenBytes() {
	const SRFMFile file = SmallSRFM();
	std::string error;
	CHECK( SaveSRFM( file, P( "a.srfm" ).c_str(), &error ) );
	Bytes g;
	g.str( "SRFM" ).u32( 1 ).u32( 1 ).u32( 2 ).u32( 3 ).u32( 2 ).u32( 1 ).u32( 16 ).u64( 0x0102030405060708ull ).u64( 0x1112131415161718ull );
	g.str( "textures/a/b" ).raw( { 0, 0, 0, 0 } );
	g.u32( 0 ).u32( 1 ).u32( 2 ).u32( 0 ).f32( 0 ).f32( 0 ).f32( 1 ).f32( 64 ).f32( 0 ).f32( 0 ).f32( 0 );
	g.u32( 3 ).u32( 0 ).u32( 5 ).u32( 0 ).f32( -1 ).f32( 0 ).f32( 0 ).f32( -512 ).f32( 16 ).f32( -8 ).f32( 0.5f );
	g.u32( 2 ).u32( 1 );
	g.u32( 0 ).u32( 0xFFFFFFFF ).u32( 1 );
	CHECK( g.b.size() == 48 + 16 + 88 + 8 + 12 );
	CHECK( ReadBytes( P( "a.srfm" ) ) == g.b );
}

void TestSHEMGoldenBytes() {
	SHEMFile file;
	file.mapHash = 7;
	file.geometryHash = 9;
	file.shaders = { "textures/abc" }; // 13 bytes, padded to 16
	SHEMFace face;
	face.key = { 1, 2, 3 };
	face.plane[0] = 0;
	face.plane[1] = 1;
	face.plane[2] = 0;
	face.plane[3] = 32;
	face.rowU[0] = 0.125f;
	face.rowU[3] = -4;
	face.rowV[2] = 0.125f;
	face.rowV[3] = 2;
	face.width = 2;
	face.height = 1;
	face.texelSize = 8;
	face.coeffs.resize( 54 );
	for ( int j = 0; j < 2; ++j ) {
		for ( int k = 0; k < 9; ++k ) {
			for ( int c = 0; c < 3; ++c ) {
				face.coeffs[( j * 9 + k ) * 3 + c] = float( j * 100 + k * 10 + c ) / 4.0f; // exact in binary16
			}
		}
	}
	face.visibility = { 0.5f, 1.0f };
	face.mask = { 1, 0 };
	file.faces = { face };
	std::string error;
	CHECK( SaveSHEM( file, P( "a.shem" ).c_str(), &error ) );

	Bytes g;
	g.str( "SHEM" ).u32( 1 ).u32( 0 ).u32( 1 ).u32( 1 ).u32( 16 ).u64( 7 ).u64( 9 );
	g.str( "textures/abc" ).raw( { 0, 0, 0, 0 } );
	g.u32( 1 ).u32( 2 ).u32( 3 ).u32( 0 ).f32( 0 ).f32( 1 ).f32( 0 ).f32( 32 ).f32( 0.125f ).f32( 0 ).f32( 0 ).f32( -4 ).f32( 0 ).f32( 0 ).f32( 0.125f ).f32( 2 ).u32( 2 ).u32( 1 ).f32( 8 );
	// Coefficient planes: hand-encoded binary16 of (j*100 + k*10 + c) / 4.
	auto half = []( int n ) -> uint16_t { // n / 4 for 0 <= n < 512, by hand
		if ( n == 0 ) {
			return 0;
		}
		int e = 0;
		while ( ( n >> ( e + 1 ) ) != 0 ) {
			++e;
		}
		// value = n * 2^-2 = (n / 2^e) * 2^(e - 2); mantissa = (n - 2^e) << (10 - e)
		const int mantissa = ( n - ( 1 << e ) ) << ( 10 - e );
		return uint16_t( ( ( e - 2 + 15 ) << 10 ) | mantissa );
	};
	for ( int k = 0; k < 9; ++k ) {
		for ( int j = 0; j < 2; ++j ) {
			for ( int c = 0; c < 3; ++c ) {
				g.u16( half( j * 100 + k * 10 + c ) );
			}
		}
	}
	g.u16( 0x3800 ).u16( 0x3C00 ); // 0.5, 1.0
	g.raw( { 1, 0 } );
	CHECK( g.b.size() == 40 + 16 + 76 + 2 * 56 + 2 );
	CHECK( ReadBytes( P( "a.shem" ) ) == g.b );
}

void TestVersionsRejected() {
	std::string error;
	CHECK( SaveSRFM( SmallSRFM(), P( "a.srfm" ).c_str(), &error ) );
	CHECK( SaveSHEM( SmallSHEM(), P( "a.shem" ).c_str(), &error ) );
	for ( const char* name : { "a.srfm", "a.shem" } ) {
		for ( uint32_t version : { 0u, 2u } ) {
			std::vector<uint8_t> bytes = ReadBytes( P( name ) );
			bytes[4] = uint8_t( version );
			WriteBytes( P( "v" ), bytes );
			error.clear();
			const bool loaded = std::string( name ).ends_with( ".srfm" ) ? LoadSRFM( P( "v" ).c_str(), &error ).has_value()
			                                                             : LoadSHEM( P( "v" ).c_str(), &error ).has_value();
			CHECK( !loaded );
			CHECK_CONTAINS( error, "version " + std::to_string( version ) );
			CHECK_CONTAINS( error, "only version 1" );
		}
	}
	// Magic swapped between the two files.
	std::vector<uint8_t> bytes = ReadBytes( P( "a.srfm" ) );
	WriteBytes( P( "m" ), bytes );
	CHECK( !LoadSHEM( P( "m" ).c_str(), &error ) );
	CHECK_CONTAINS( error, "magic" );
}

// Expects the save to fail with `part` in the message and leave no file.
void ExpectSRFMRefused( const SRFMFile& file, const char* part ) {
	std::string error;
	const size_t before = FileCount();
	CHECK( !SaveSRFM( file, P( "r.srfm" ).c_str(), &error ) );
	CHECK_CONTAINS( error, part );
	CHECK( FileCount() == before );
}
void ExpectSHEMRefused( const SHEMFile& file, const char* part ) {
	std::string error;
	const size_t before = FileCount();
	CHECK( !SaveSHEM( file, P( "r.shem" ).c_str(), &error ) );
	CHECK_CONTAINS( error, part );
	CHECK( FileCount() == before );
}

void TestWriterRefusals() {
	{ // The spec's scenario: (0, 5, 1) then (0, 2, 0).
		SHEMFile file = SmallSHEM();
		file.faces[0].key = { 0, 5, 1 };
		file.faces[1].key = { 0, 2, 0 };
		ExpectSHEMRefused( file, "faces[1]" );
	}
	{
		SHEMFile file = SmallSHEM();
		file.faces[1].key = file.faces[0].key; // duplicate
		ExpectSHEMRefused( file, "strictly ascending" );
	}
	{
		SRFMFile file = SmallSRFM();
		std::swap( file.faces[0], file.faces[1] );
		ExpectSRFMRefused( file, "faces[1]" );
	}
	{
		SHEMFile file = SmallSHEM();
		file.faces[1].shader = 1;
		ExpectSHEMRefused( file, "shader index 1" );
	}
	{
		SRFMFile file = SmallSRFM();
		file.shaders[0] = "";
		ExpectSRFMRefused( file, "shaders[0] is empty" );
		file.shaders[0] = std::string( "a\0b", 3 );
		ExpectSRFMRefused( file, "shaders[0] holds a NUL" );
	}
	{
		SHEMFile file = SmallSHEM();
		file.faces[0].plane[2] = 1.002f;
		ExpectSHEMRefused( file, "normal length" );
		file.faces[0].plane[2] = 1.0009f; // within 1e-3
		std::string error;
		CHECK( SaveSHEM( file, P( "ok.shem" ).c_str(), &error ) );
	}
	{
		SHEMFile file = SmallSHEM();
		file.faces[0].plane[3] = NAN;
		ExpectSHEMRefused( file, "plane[3]" );
		file = SmallSHEM();
		file.faces[1].rowV[3] = INFINITY;
		ExpectSHEMRefused( file, "faces[1] rowV[3]" );
		file = SmallSHEM();
		file.faces[0].texelSize = NAN;
		ExpectSHEMRefused( file, "texel size" );
		SRFMFile srfm = SmallSRFM();
		srfm.faces[1].offset[2] = NAN;
		ExpectSRFMRefused( srfm, "faces[1] offset[2]" );
	}
	{
		SHEMFile file = SmallSHEM();
		file.faces[0] = TexturedFace( { 0, 0, 0 }, 0, 1, 0 );
		ExpectSHEMRefused( file, "width 0" );
		file.faces[0] = TexturedFace( { 0, 0, 0 }, 1, 4097, 0 );
		ExpectSHEMRefused( file, "height 4097" );
	}
	{
		SHEMFile file = SmallSHEM();
		file.faces[0].coeffs[30] = INFINITY;
		ExpectSHEMRefused( file, "coefficient 30" );
		file = SmallSHEM();
		file.faces[0].coeffs.pop_back();
		ExpectSHEMRefused( file, "coefficients" );
		file = SmallSHEM();
		file.faces[0].visibility[2] = 1.5f;
		ExpectSHEMRefused( file, "visibility of texel 2" );
		file.faces[0].visibility[2] = -0.001f;
		ExpectSHEMRefused( file, "visibility of texel 2" );
		file = SmallSHEM();
		file.faces[1].mask[0] = 2;
		ExpectSHEMRefused( file, "mask of texel 0" );
	}
	{
		SRFMFile file = SmallSRFM();
		file.triangleFaces[1] = 2;
		ExpectSRFMRefused( file, "triangleFaces[1] face index 2" );
		file = SmallSRFM();
		file.surfaceTriangles[1] = 2;
		ExpectSRFMRefused( file, "sum to 4" );
		file = SmallSRFM();
		file.triangleFaces[2] = 0;
		ExpectSRFMRefused( file, "faces[1] key (3, 0, 5) is referenced by no triangle" );
		file = SmallSRFM();
		file.flags = 2;
		ExpectSRFMRefused( file, "unknown bits" );
		SHEMFile shem = SmallSHEM();
		shem.flags = 0x80000000u;
		ExpectSHEMRefused( shem, "unknown bits" );
	}
}

void TestEmptyMapping() {
	SHEMFile file;
	file.mapHash = 1;
	std::string error;
	CHECK( SaveSHEM( file, P( "e.shem" ).c_str(), &error ) );
	CHECK( ReadBytes( P( "e.shem" ) ).size() == 40 );
	const auto back = LoadSHEM( P( "e.shem" ).c_str(), &error );
	CHECK( back.has_value() );
	CHECK( back && back->faces.empty() && back->shaders.empty() && back->mapHash == 1 );
}

void TestReaderSizes() {
	std::string error;
	CHECK( SaveSHEM( SmallSHEM(), P( "a.shem" ).c_str(), &error ) );
	CHECK( SaveSRFM( SmallSRFM(), P( "a.srfm" ).c_str(), &error ) );
	for ( const char* name : { "a.shem", "a.srfm" } ) {
		const bool shem = std::string( name ).ends_with( ".shem" );
		const size_t table = shem ? 40 : 48, tableBytes = shem ? 12 : 16;
		const std::vector<uint8_t> good = ReadBytes( P( name ) );
		auto load = [&]( const std::vector<uint8_t>& bytes ) {
			error.clear();
			return shem ? ParseSHEM( bytes, &error ).has_value() : ParseSRFM( bytes, &error ).has_value();
		};
		CHECK( load( good ) );
		std::vector<uint8_t> shorter( good.begin(), good.end() - 1 );
		CHECK( !load( shorter ) );
		CHECK_CONTAINS( error, std::to_string( good.size() - 1 ) );
		CHECK_CONTAINS( error, std::to_string( good.size() ) );
		std::vector<uint8_t> longer = good;
		longer.push_back( 0 );
		CHECK( !load( longer ) );
		CHECK_CONTAINS( error, std::to_string( good.size() + 1 ) );
		CHECK( !load( std::vector<uint8_t>( good.begin(), good.begin() + 20 ) ) );
		// A huge face count must fail the size check, not allocate.
		std::vector<uint8_t> huge = good;
		const size_t faceCountAt = shem ? 16 : 24;
		huge[faceCountAt] = huge[faceCountAt + 1] = huge[faceCountAt + 2] = huge[faceCountAt + 3] = 0xFF;
		CHECK( !load( huge ) );
		// Non-zero padding in the string table.
		std::vector<uint8_t> padded = good;
		padded[table + tableBytes - 1] = 1;
		CHECK( !load( padded ) );
		CHECK_CONTAINS( error, "padding" );
		// No NUL: the shader name fills the whole table.
		std::vector<uint8_t> nonul = good;
		for ( size_t i = table; i < table + tableBytes; ++i ) {
			nonul[i] = 'x';
		}
		CHECK( !load( nonul ) );
		CHECK_CONTAINS( error, "no NUL" );
	}
	{ // Anything the writer refuses: a mask value of 2.
		std::vector<uint8_t> bytes = ReadBytes( P( "a.shem" ) );
		bytes.back() = 2;
		CHECK( !ParseSHEM( bytes, &error ) );
		CHECK_CONTAINS( error, "mask" );
	}
	{ // A texture size of 0 in the face table.
		std::vector<uint8_t> bytes = ReadBytes( P( "a.shem" ) );
		const size_t widthAt = 40 + 12 + 64; // the first face's width
		std::memset( &bytes[widthAt], 0, 4 );
		CHECK( !ParseSHEM( bytes, &error ) );
		CHECK_CONTAINS( error, "outside 1..4096" );
	}
	{ // A non-finite binary16 coefficient.
		std::vector<uint8_t> bytes = ReadBytes( P( "a.shem" ) );
		const size_t first = 40 + 12 + 2 * 76;
		bytes[first] = 0x00;
		bytes[first + 1] = 0x7C;
		CHECK( !ParseSHEM( bytes, &error ) );
		CHECK_CONTAINS( error, "not finite" );
	}
	CHECK( !LoadSHEM( P( "missing.shem" ).c_str(), &error ) );
	CHECK_CONTAINS( error, "cannot open" );
}

void TestRoundTrips() {
	std::string error;
	SHEMFile shem = SmallSHEM();
	shem.flags = c_flagRegion;
	shem.shaders.push_back( "textures/longer/name_here" );
	shem.faces.push_back( TexturedFace( { 2, 7, 0 }, 5, 4, 1e-6f ) );
	shem.faces.back().shader = 1;
	shem.faces.back().coeffs[3] = 70000.0f; // clamps to 65504
	CHECK( SaveSHEM( shem, P( "r.shem" ).c_str(), &error ) );
	const auto back = LoadSHEM( P( "r.shem" ).c_str(), &error );
	CHECK( back.has_value() );
	if ( back ) {
		CHECK( back->flags == shem.flags && back->mapHash == shem.mapHash && back->geometryHash == shem.geometryHash );
		CHECK( back->shaders == shem.shaders );
		CHECK( back->faces.size() == shem.faces.size() );
		for ( size_t f = 0; f < back->faces.size() && f < shem.faces.size(); ++f ) {
			const SHEMFace& a = shem.faces[f];
			const SHEMFace& b = back->faces[f];
			CHECK( a.key == b.key && a.shader == b.shader && a.width == b.width && a.height == b.height && a.texelSize == b.texelSize );
			CHECK( std::memcmp( a.plane, b.plane, 16 ) == 0 && std::memcmp( a.rowU, b.rowU, 16 ) == 0 && std::memcmp( a.rowV, b.rowV, 16 ) == 0 );
			bool same = a.coeffs.size() == b.coeffs.size();
			for ( size_t i = 0; same && i < a.coeffs.size(); ++i ) {
				same = HalfToFloat( FloatToHalf( a.coeffs[i] ) ) == b.coeffs[i];
			}
			CHECK( same );
			CHECK( a.mask == b.mask );
			bool vis = a.visibility.size() == b.visibility.size();
			for ( size_t i = 0; vis && i < a.visibility.size(); ++i ) {
				vis = HalfToFloat( FloatToHalf( a.visibility[i] ) ) == b.visibility[i];
			}
			CHECK( vis );
		}
		CHECK( back->faces.size() == 3 && back->faces[2].coeffs[3] == 65504.0f );
	}
	SRFMFile srfm = SmallSRFM();
	CHECK( SaveSRFM( srfm, P( "r.srfm" ).c_str(), &error ) );
	const auto keys = LoadSRFM( P( "r.srfm" ).c_str(), &error );
	CHECK( keys.has_value() );
	if ( keys ) {
		CHECK( keys->flags == srfm.flags && keys->mapHash == srfm.mapHash && keys->geometryHash == srfm.geometryHash );
		CHECK( keys->shaders == srfm.shaders && keys->surfaceTriangles == srfm.surfaceTriangles && keys->triangleFaces == srfm.triangleFaces );
		CHECK( keys->faces.size() == 2 && keys->faces[1].key == srfm.faces[1].key && keys->faces[1].offset[0] == 16.0f && keys->faces[1].plane[3] == -512.0f );
	}
}

void TestHalfParity() {
	using q3map2_extension_internal::FloatToHalf;
	size_t mismatches = 0;
	// Every 4096th float bit pattern, plus edges.
	for ( uint64_t bits = 0; bits <= 0xFFFFFFFFull; bits += 4093 ) {
		float value;
		const uint32_t b = uint32_t( bits );
		std::memcpy( &value, &b, 4 );
		if ( std::isnan( value ) ) {
			continue;
		}
		if ( sheditormap::FloatToHalf( value ) != FloatToHalf( value ) ) {
			++mismatches;
		}
	}
	for ( float value : { 0.0f, -0.0f, 65504.0f, 65520.0f, 1e9f, -1e9f, 5.9604645e-8f, 2.9802322e-8f, 2.98023259e-8f, 6.1035156e-5f, INFINITY, -INFINITY } ) {
		if ( sheditormap::FloatToHalf( value ) != FloatToHalf( value ) ) {
			++mismatches;
		}
	}
	CHECK( mismatches == 0 );
	for ( uint32_t h = 0; h < 0x10000; ++h ) {
		if ( ( h & 0x7C00 ) == 0x7C00 ) {
			continue;
		}
		const float a = sheditormap::HalfToFloat( uint16_t( h ) );
		const float b = q3map2_extension_internal::HalfToFloat( uint16_t( h ) );
		if ( std::memcmp( &a, &b, 4 ) != 0 ) {
			++mismatches;
		}
	}
	CHECK( mismatches == 0 );
}

void TestFnvReference() {
	// The FNV-1a 64 reference vectors.
	CHECK( HashBytes( "", 0 ) == 0xcbf29ce484222325ull );
	CHECK( HashBytes( "a", 1 ) == 0xaf63dc4c8601ec8cull );
	CHECK( HashBytes( "foobar", 6 ) == 0x85944171f73967e8ull );
	// The geometry hash feeds type, counts, xyz, then indexes, little-endian.
	struct Vert
	{
		float xyz[3];
		float other[2];
	};
	const Vert verts[2] = { { { 1, 2, 3 }, { 9, 9 } }, { { -4, 5, 0.5f }, { 9, 9 } } };
	const int indexes[3] = { 0, 1, 0 };
	Fnv1a64 hash;
	HashSurface( hash, 1, verts[0].xyz, 2, sizeof( Vert ), indexes, 3 );
	Bytes b;
	b.u32( 1 ).u32( 2 ).u32( 3 ).f32( 1 ).f32( 2 ).f32( 3 ).f32( -4 ).f32( 5 ).f32( 0.5f ).u32( 0 ).u32( 1 ).u32( 0 );
	CHECK( hash.value() == HashBytes( b.b.data(), b.b.size() ) );
}

void TestCornerTexelCentre() {
	// A frame on the plane x = 512 (normal +x): u along y over 16, v along z
	// over 16, shifted so that the rectangle's corner (y = -32, z = 64) is
	// texel (0, 0)'s lower corner.
	SHEMFace face = TexturedFace( { 0, 0, 0 }, 4, 4, 0 );
	face.plane[0] = 1;
	face.plane[1] = 0;
	face.plane[2] = 0;
	face.plane[3] = 512;
	face.rowU[0] = 0;
	face.rowU[1] = 1.0f / 16;
	face.rowU[2] = 0;
	face.rowU[3] = 32.0f / 16;
	face.rowV[0] = 0;
	face.rowV[1] = 0;
	face.rowV[2] = 1.0f / 16;
	face.rowV[3] = -64.0f / 16;
	double p[3];
	CHECK( TexelToPoint( face, 0.5, 0.5, p ) );
	CHECK( std::fabs( p[0] - 512 ) < 1e-6 && std::fabs( p[1] - ( -24 ) ) < 1e-6 && std::fabs( p[2] - 72 ) < 1e-6 );
	double u, v;
	PointToTexel( face, p, u, v );
	CHECK( std::fabs( u - 0.5 ) < 1e-3 && std::fabs( v - 0.5 ) < 1e-3 );
}

void TestFailedWriteKeepsOld() {
	// The target is a directory holding a file: the rename fails, the
	// directory and its file stay, and no .tmp remains.
	const fs::path target = g_dir / "t.shem";
	fs::create_directory( target );
	WriteBytes( ( target / "inside" ).string(), { 1, 2, 3 } );
	std::string error;
	CHECK( !SaveSHEM( SmallSHEM(), target.string().c_str(), &error ) );
	CHECK_CONTAINS( error, "cannot rename" );
	CHECK( fs::is_directory( target ) );
	CHECK( ReadBytes( ( target / "inside" ).string() ) == std::vector<uint8_t>( { 1, 2, 3 } ) );
	CHECK( !fs::exists( g_dir / "t.shem.tmp" ) );
	// A missing directory fails at create, writing nothing.
	CHECK( !SaveSRFM( SmallSRFM(), ( g_dir / "no" / "x.srfm" ).string().c_str(), &error ) );
	CHECK_CONTAINS( error, "cannot create" );
	// An existing file is replaced whole.
	const std::string path = P( "old.srfm" );
	WriteBytes( path, std::vector<uint8_t>( 1000, 7 ) );
	CHECK( SaveSRFM( SmallSRFM(), path.c_str(), &error ) );
	CHECK( ReadBytes( path ) == SerializeSRFM( SmallSRFM() ) );
}

} // namespace

int main() {
	const struct
	{
		const char* name;
		void ( *run )();
	} tests[] = {
		{ "SRFMGoldenBytes", TestSRFMGoldenBytes },
		{ "SHEMGoldenBytes", TestSHEMGoldenBytes },
		{ "VersionsRejected", TestVersionsRejected },
		{ "WriterRefusals", TestWriterRefusals },
		{ "EmptyMapping", TestEmptyMapping },
		{ "ReaderSizes", TestReaderSizes },
		{ "RoundTrips", TestRoundTrips },
		{ "HalfParity", TestHalfParity },
		{ "FnvReference", TestFnvReference },
		{ "CornerTexelCentre", TestCornerTexelCentre },
		{ "FailedWriteKeepsOld", TestFailedWriteKeepsOld },
	};
	for ( const auto& test : tests ) {
		g_test = test.name;
		std::error_code ec;
		g_dir = fs::temp_directory_path( ec ) / ( std::string( "sheditormap_test_" ) + test.name + "_" + std::to_string( getpid() ) );
		fs::remove_all( g_dir, ec );
		fs::create_directories( g_dir, ec );
		const int before = g_failures;
		test.run();
		std::printf( "%s %s\n", g_failures == before ? "PASS" : "FAIL", test.name );
		fs::remove_all( g_dir, ec );
	}
	std::printf( "sheditormap_test: %d checks, %d failed\n", g_checks, g_failures );
	return g_failures == 0 ? 0 : 1;
}
