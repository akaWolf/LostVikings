// config_dir.h — where a player's settings files live: v2_options.cfg, which the options menu writes, and
// vikings_keymap.cfg, which the game reads alone.
//
// A settings file is looked for in three directories, in this order:
//   the working directory
//   the directory of the executable — a release bundle is one directory
//   the user's settings directory of the system:
//       Linux and the other Unixes   $XDG_CONFIG_HOME/lostvikings — an absolute path — else $HOME/.config/lostvikings
//       Windows                      the directory LostVikings of %APPDATA%
//       macOS                        $HOME/Library/Application Support/LostVikings
// The file that is read is the first of them that can also be written; where none can, the first that is there.
// So a file the player cannot change — a bundle installed read-only, a medium — gives the defaults, and what the
// player sets over it, written to the settings directory, is what the next start reads.
// A file is written back where it was read from while that can be done, and into the settings directory
// otherwise — created with its parents when it is first needed — also when no file was found at all.
#pragma once
#include <cstdio>
#include <string>
#include <vector>

// The user's settings directory with a separator at its end; empty when the environment names none (no HOME, no
// APPDATA). Nothing is created.
std::string v2_user_config_dir();
// The settings file `name` to read among the directories `dirs` — in the order of the lookup, each ending with
// a separator or empty: the working directory — by the rule above: its path, or empty when it is in none of
// them. *writable: the file can be written back.
std::string v2_config_find_in(const char* name, const std::vector<std::string>& dirs, bool* writable = nullptr);
// The same in the game's three directories.
std::string v2_config_find(const char* name, bool* writable = nullptr);
// Opens the settings file `name` for writing: the file it was read from (`read_from`; empty: none was found)
// when that opens, else the file of that name in the settings directory `user_dir` (made with its parents; an
// empty one is no directory). Where none was read and there is no settings directory to be had, the working
// directory's file — the place before there were three. *path: the file opened. nullptr: nothing can be written.
FILE* v2_config_open_for_write_in(const char* name, const std::string& read_from, const std::string& user_dir, std::string* path);
// The same with the user's settings directory.
FILE* v2_config_open_for_write(const char* name, const std::string& read_from, std::string* path);
// The key map of a start: the file `named` on the command line when one is (it is taken as given), else the
// player's vikings_keymap.cfg by the lookup above, else the built-in table (v2_keymap.h).
void v2_keymap_load_from_settings(const char* named);
