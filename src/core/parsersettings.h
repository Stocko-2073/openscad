#pragma once

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

// A path that couldn't be checked or opened, as opposed to one that isn't there, and why.
struct PathError {
  fs::path path;
  std::error_code error;
};

extern int parser_error_pos;

/**
 * Initialize library path.
 */
void parser_init();

/**
 * Rebuild the library path after a BOSL2 update, keeping the OPENSCADPATH
 * entries parser_init() resolved.
 */
void refresh_library_path();

fs::path search_libs(const fs::path& localpath, PathError *unreadable = nullptr);
// When nothing is found, *unreadable holds the first candidate that couldn't be checked, if any.
fs::path find_valid_path(const fs::path& sourcepath, const fs::path& localpath,
                         const std::vector<std::string> *openfilenames = nullptr,
                         PathError *unreadable = nullptr);
fs::path get_library_for_path(const fs::path& localpath);

const std::vector<std::string>& get_library_path();