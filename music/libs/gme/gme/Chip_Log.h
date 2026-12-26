#ifndef CHIP_LOG_H
#define CHIP_LOG_H

#include <stdint.h>
#include <vector>

// Retro Tracks: what a song writes to the sound chip, a number for each call of its play routine (see music/src/main/cpp/packs/packs.cpp, chipLength).
struct Chip_Log {
	std::vector<uint64_t> all, notes; // every write, and the writes that start a note
	void write( unsigned addr, int data, bool note )
	{
		if ( all.empty() )
			return;
		uint64_t v = (uint64_t) (addr & 0xFFFF) << 8 | (data & 0xFF);
		all.back() = (all.back() ^ (v + 1)) * 0x9E3779B97F4A7C15ull;
		all.back() ^= all.back() >> 29;
		if ( note )
		{
			notes.back() = (notes.back() ^ (v + 1)) * 0x9E3779B97F4A7C15ull;
			notes.back() ^= notes.back() >> 29;
		}
	}
	void frame() { all.push_back( 0 ); notes.push_back( 0 ); }
};
extern thread_local Chip_Log* chip_log;

#endif
