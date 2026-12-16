// inflate.h - a zlib stream (RFC 1950) decoded: what a Visual Pinball primitive's mesh
// records (M3CX, M3CI) hold. Python's zlib.decompress, for patch_turtles.cpp's lit overlays.
#pragma once
#include <string>

namespace unspike::vpx {

// `in` inflated into `out`. False, with `out` unspecified, on a stream that is not zlib's.
bool zlib_inflate(const std::string& in, std::string& out);

}  // namespace unspike::vpx
