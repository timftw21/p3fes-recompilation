#pragma once
// p3fes-tool census, the assets' part: what the three CVM archives hold (DESIGN.txt section 1).

#include "common/json.h"
#include "install/disc.h"

namespace p3fes {

// Writes asset_extensions.tsv, asset_directories.tsv, asset_magics.tsv, texture_formats.tsv,
// audio_streams.tsv, movies.tsv and renderware_chunks.tsv into `knowledge`, and a summary into `out` (an
// open JSON object).
size_t census_movies(const Disc& disc, const fs::path& knowledge);
void census_assets(const Disc& disc, const fs::path& knowledge, JsonWriter& out);

}  // namespace p3fes
