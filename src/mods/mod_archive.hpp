#pragma once

#include "mods/mod_manager.hpp"

#include <string>

namespace ch::mods {

// Inspects a mod source path (.zip, .collexmod archive, or plain directory).
// Validates manifest, paths, extensions, and size caps without installing files.
bool inspect_mod_source(const std::string& path, ModDescriptor& out_desc, std::string* out_err = nullptr);

// Installs a validated mod from a .zip, .collexmod archive, or directory into mods_root/<id>/.
// Uses atomic staging rename and supports single top-level wrapper folders inside archives.
bool install_mod_from_path(const std::string& source_path,
                           const std::string& mods_root,
                           ModDescriptor& out_desc,
                           std::string* out_err = nullptr);

// Safely removes an installed mod directory inside mods_root.
bool uninstall_mod(const std::string& mods_root, const std::string& mod_id, std::string* out_err = nullptr);

// Generates working starter mods showcasing Modding API v2 (console, custom planets, starships).
bool create_starter_console_mod(const std::string& mods_root, std::string* out_err = nullptr);
bool create_starter_space_mod(const std::string& mods_root, std::string* out_err = nullptr);

// Opens mods folder in the platform file manager (non-blocking, directory-checked).
bool open_folder_in_file_manager(const std::string& dir_path);

} // namespace ch::mods
