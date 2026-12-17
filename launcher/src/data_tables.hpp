#pragma once

// Where the launcher downloads Falcon's data tables from, and the SHA-256 the zip must have. Written by tools/make_data_tables.ps1 when a release is made (it zips the tables, takes their
// hash and puts it here); the launcher refuses a zip that does not match.
//
// These are Minecraft 26.4's exported tables (registries, block facts, model states, ...), packed by tools/make_data_tables.ps1.
// The launcher carries the version in the zip's name and GameFiles::installTables refuses to install a zip named for another
// version, so 26.3's tables can never end up being read as 26.4's (their block and item ids differ).
namespace launcher {

inline constexpr const char* kDataTablesUrl = "https://github.com/1230ahmadqwerty-svg/Falcon/releases/download/data-tables-26.4/falcon-data-26.4.zip";
inline constexpr const char* kDataTablesSha256 = "b4cddc78f55072a66f78f11b2d6ff6788d97de85b5a124cebba1a06ae91a92e9";
inline constexpr unsigned long long kDataTablesSize = 2608966;

}  // namespace launcher
