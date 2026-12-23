#pragma once

#include <cstddef>
#include <cstdint>

// The caller owns the output buffer, in native RGB565.
bool bambu_decode_thumbnail(const char* bytes, size_t size, uint16_t* pixels);
