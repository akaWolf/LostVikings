// picture.h — what picture.cpp compares: what a flip shows, and the bytes a sprite is painted from.
#pragma once
#include <cstdint>

struct GameState;

// A flip of the engine: the page of the VGA it shows (rows of 320 pixels, 176 of them) and the engine's own composition of
// the same moment — the map, the display list, the text —, which is the picture the game presents. They must be one: the VGA
// is the original's, byte for byte, at the next place the two programs meet (verify/world.cpp). A screen without a tile map
// (LEVELF_NO_MAP) is presented from the page by the game too and is passed over. A difference ends a headless run:
// "picture".
void v2_verify_picture(const GameState& g, const uint8_t* page, const uint8_t* composed);

// The bytes the mirror paints a sprite from against the original's: the whole strip stream a type handler of the late
// sprite pass (sub_1DD9C) is about to draw — n bytes, masks and data, from seg:start, the offset wrapping in 16 bits
// as the original's addressing does — must be what the original's memory holds at those addresses. Both sides stand
// behind their sub_1406D of the same pass there, so the bytes are comparable. A difference ends a headless run:
// "sprite-stream".
void v2_verify_sprite_stream(int16_t slot, uint16_t seg, uint16_t start, uint32_t n, const uint8_t* mirror);
