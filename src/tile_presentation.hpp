#pragma once
#include <cstddef>
#include <cstring>

struct TileContentArea { int width, height; };
// Matches the 480x480 content grid, including the card padding guard.
constexpr TileContentArea tile_content_area(std::size_t count) {
    const int columns=count>=4?2:1;
    const int rows=static_cast<int>(count)/columns;
    return {(columns==2?226:460)-20,(410-(rows-1)*8)/rows-20};
}
enum class TileDataStatus { Fresh, Stale, Missing };
inline TileDataStatus tile_data_status(bool valid,bool stale,const char *formatted) {
    if(valid && stale)return TileDataStatus::Stale;
    if(!valid || !formatted[0] || std::strcmp(formatted,"--")==0)return TileDataStatus::Missing;
    return TileDataStatus::Fresh;
}
