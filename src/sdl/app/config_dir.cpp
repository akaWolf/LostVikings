// config_dir.cpp — the three directories of a player's settings files and the rule that picks one (app/config_dir.h).
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>    // _mkdir
#endif
#include <SDL2/SDL.h>
#include "app/config_dir.h"
#include "debug/vars.h"
#include "v2_keymap.h"

namespace {
bool can_read(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (f) fclose(f);
    return f != nullptr;
}
// Opened for update: the file is there and may be written. Nothing of it changes.
bool can_write(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r+");
    if (f) fclose(f);
    return f != nullptr;
}
bool is_separator(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}
// The directory is there behind the call: it was made, or it stood already.
bool make_dir(const std::string& dir) {
#ifdef _WIN32
    if (_mkdir(dir.c_str()) == 0) return true;
#else
    if (mkdir(dir.c_str(), 0700) == 0) return true;   // the XDG specification's mode for a settings directory that is not there yet
#endif
    struct stat st;
    return stat(dir.c_str(), &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}
// The directory `dir` — a path with a separator at its end — and every parent of it that is not there yet.
bool make_dirs(const std::string& dir) {
    for (size_t i = 1; i < dir.size(); i++) {
        if (!is_separator(dir[i]) || is_separator(dir[i - 1])) continue;
#ifdef _WIN32
        if (i == 2 && dir[1] == ':') continue;                // "C:" before the first separator: a drive is no directory to make
#endif
        if (!make_dir(dir.substr(0, i))) return false;
    }
    return true;
}
}  // namespace

std::string v2_user_config_dir() {
    // a variable set to nothing names nothing
#if defined(_WIN32)
    if (!dbg::has_value("APPDATA")) return std::string();
    return std::string(dbg::var("APPDATA")) + "\\LostVikings\\";
#elif defined(__APPLE__)
    if (!dbg::has_value("HOME")) return std::string();
    return std::string(dbg::var("HOME")) + "/Library/Application Support/LostVikings/";
#else
    // XDG Base Directory: $XDG_CONFIG_HOME when it is set to an absolute path (a relative one is to be ignored),
    // $HOME/.config otherwise
    if (dbg::has_value("XDG_CONFIG_HOME") && dbg::var("XDG_CONFIG_HOME")[0] == '/')
        return std::string(dbg::var("XDG_CONFIG_HOME")) + "/lostvikings/";
    if (!dbg::has_value("HOME")) return std::string();
    return std::string(dbg::var("HOME")) + "/.config/lostvikings/";
#endif
}

std::string v2_config_find_in(const char* name, const std::vector<std::string>& dirs, bool* writable) {
    for (int pass = 0; pass < 2; pass++) {
        for (const std::string& dir : dirs) {
            const std::string path = dir + name;
            if (pass == 0 ? can_write(path) : can_read(path)) {
                if (writable) *writable = pass == 0;
                return path;
            }
        }
    }
    if (writable) *writable = false;
    return std::string();
}

std::string v2_config_find(const char* name, bool* writable) {
    std::vector<std::string> dirs;
    dirs.push_back(std::string());                                              // the working directory
    if (char* base = SDL_GetBasePath()) { dirs.push_back(base); SDL_free(base); }   // ends with the separator
    const std::string user = v2_user_config_dir();
    if (!user.empty()) dirs.push_back(user);
    return v2_config_find_in(name, dirs, writable);
}

FILE* v2_config_open_for_write_in(const char* name, const std::string& read_from, const std::string& user_dir, std::string* path) {
    if (!read_from.empty()) {
        if (FILE* f = fopen(read_from.c_str(), "w")) { if (path) *path = read_from; return f; }
    }
    if (!user_dir.empty() && make_dirs(user_dir)) {
        const std::string p = user_dir + name;
        if (FILE* f = fopen(p.c_str(), "w")) { if (path) *path = p; return f; }
    }
    if (read_from.empty()) {
        if (FILE* f = fopen(name, "w")) { if (path) *path = name; return f; }
    }
    return nullptr;
}

FILE* v2_config_open_for_write(const char* name, const std::string& read_from, std::string* path) {
    return v2_config_open_for_write_in(name, read_from, v2_user_config_dir(), path);
}

void v2_keymap_load_from_settings(const char* named) {
    if (named && *named) { v2_keymap_load(named); return; }
    const std::string found = v2_config_find("vikings_keymap.cfg");
    v2_keymap_load(found.empty() ? nullptr : found.c_str());
}
