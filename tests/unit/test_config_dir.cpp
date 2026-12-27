// The settings files' directories (src/sdl/app/config_dir.h): the user's directory as the environment names it,
// the file that is read among several directories and the file that is written.
#ifndef _WIN32
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
#include "unit.h"
#include "app/config_dir.h"

namespace {
// An environment variable set or removed for a test, and put back behind it.
struct EnvKeep {
    std::string name, old;
    bool had;
    EnvKeep(const char* n, const char* value) : name(n) {
        const char* v = getenv(n);
        had = v != nullptr;
        if (had) old = v;
        if (value) setenv(n, value, 1); else unsetenv(n);
    }
    ~EnvKeep() { if (had) setenv(name.c_str(), old.c_str(), 1); else unsetenv(name.c_str()); }
};
// A stand of three directories under a fresh temporary one — `a/`, `b/` and `c/` in the order of a lookup — and a
// place `user/` for a settings directory that is not made. Everything a test may have left is removed at the end.
struct Stand {
    std::string root, a, b, c, user, deep;
    Stand() {
        const char* tmp = getenv("TMPDIR");
        std::string pattern = std::string((tmp && *tmp) ? tmp : "/tmp") + "/lv_unit_cfg_XXXXXX";
        std::vector<char> buf(pattern.begin(), pattern.end());
        buf.push_back(0);
        root = mkdtemp(buf.data()) ? buf.data() : "";
        a = root + "/a/"; b = root + "/b/"; c = root + "/c/"; user = root + "/user/"; deep = root + "/user/of/the/system/";
        mkdir(a.c_str(), 0700); mkdir(b.c_str(), 0700); mkdir(c.c_str(), 0700);
    }
    ~Stand() {
        for (const std::string* d : { &a, &b, &c, &user, &deep }) {
            chmod((*d + "set.cfg").c_str(), 0600);
            unlink((*d + "set.cfg").c_str());
        }
        unlink((root + "/work/set.cfg").c_str());
        for (const char* d : { "/user/of/the/system", "/user/of/the", "/user/of", "/user", "/work", "/a", "/b", "/c", "" })
            rmdir((root + d).c_str());
    }
};
void put(const std::string& path, const char* text, mode_t mode = 0600) {
    FILE* f = fopen(path.c_str(), "w");
    if (f) { fputs(text, f); fclose(f); }
    chmod(path.c_str(), mode);
}
std::string get(const std::string& path) {
    std::string t;
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return "(no file)";
    for (int ch; (ch = fgetc(f)) != EOF; ) t += (char)ch;
    fclose(f);
    return t;
}
bool exists(const std::string& path) { struct stat st; return stat(path.c_str(), &st) == 0; }
// The superuser writes a file whatever its mode says: the cases of a file that cannot be written need another user.
bool superuser() { return geteuid() == 0; }
}  // namespace

#ifndef __APPLE__
UNIT_TEST(config_dir_the_users_directory_is_the_one_the_environment_names) {
    {   EnvKeep x("XDG_CONFIG_HOME", "/somewhere/config"), h("HOME", "/home/player");
        CHECK_STR(v2_user_config_dir(), "/somewhere/config/lostvikings/"); }
    {   EnvKeep x("XDG_CONFIG_HOME", nullptr), h("HOME", "/home/player");
        CHECK_STR(v2_user_config_dir(), "/home/player/.config/lostvikings/"); }
    {   EnvKeep x("XDG_CONFIG_HOME", ""), h("HOME", "/home/player");                      // set to nothing: not set
        CHECK_STR(v2_user_config_dir(), "/home/player/.config/lostvikings/"); }
    {   EnvKeep x("XDG_CONFIG_HOME", "relative/config"), h("HOME", "/home/player");       // not an absolute path: passed over
        CHECK_STR(v2_user_config_dir(), "/home/player/.config/lostvikings/"); }
    {   EnvKeep x("XDG_CONFIG_HOME", nullptr), h("HOME", nullptr);
        CHECK_STR(v2_user_config_dir(), ""); }
    {   EnvKeep x("XDG_CONFIG_HOME", "/somewhere/config"), h("HOME", nullptr);            // the settings' own variable is enough
        CHECK_STR(v2_user_config_dir(), "/somewhere/config/lostvikings/"); }
}
#endif

UNIT_TEST(config_find_takes_the_first_file_in_the_order_of_the_directories) {
    Stand s;
    const std::vector<std::string> dirs = { s.a, s.b, s.c };
    bool w = true;
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), "");          // in none of them
    CHECK(!w);
    put(s.c + "set.cfg", "c\n");
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.c + "set.cfg");
    CHECK(w);
    put(s.b + "set.cfg", "b\n");
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.b + "set.cfg");
    put(s.a + "set.cfg", "a\n");
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.a + "set.cfg");
    CHECK(w);
    CHECK_STR(v2_config_find_in("other.cfg", dirs), "");            // another name is another file
}

UNIT_TEST(config_find_takes_a_file_that_can_be_written_before_one_that_cannot) {
    if (superuser()) return;
    Stand s;
    const std::vector<std::string> dirs = { s.a, s.b, s.c };
    bool w = true;
    put(s.a + "set.cfg", "a\n", 0400);
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.a + "set.cfg");      // the only one there: it gives the defaults
    CHECK(!w);
    put(s.c + "set.cfg", "c\n");
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.c + "set.cfg");      // the player's own, behind it in the order
    CHECK(w);
    put(s.b + "set.cfg", "b\n", 0400);
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.c + "set.cfg");
    chmod((s.b + "set.cfg").c_str(), 0600);
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.b + "set.cfg");      // two that can be written: the order again
}

UNIT_TEST(config_write_goes_back_to_the_file_that_was_read) {
    Stand s;
    put(s.b + "set.cfg", "old\n");
    std::string path;
    FILE* f = v2_config_open_for_write_in("set.cfg", s.b + "set.cfg", s.user, &path);
    CHECK(f != nullptr);
    if (f) { fputs("new\n", f); fclose(f); }
    CHECK_STR(path, s.b + "set.cfg");
    CHECK_STR(get(s.b + "set.cfg"), "new\n");
    CHECK(!exists(s.user));                                         // the settings directory is not made for nothing
}

UNIT_TEST(config_write_of_a_file_that_was_nowhere_goes_to_the_settings_directory) {
    Stand s;
    std::string path;
    FILE* f = v2_config_open_for_write_in("set.cfg", "", s.deep, &path);     // three directories deep: each is made
    CHECK(f != nullptr);
    if (f) { fputs("first\n", f); fclose(f); }
    CHECK_STR(path, s.deep + "set.cfg");
    CHECK_STR(get(s.deep + "set.cfg"), "first\n");
    struct stat st;
    CHECK(stat(s.deep.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);    // the player's own
    f = v2_config_open_for_write_in("set.cfg", path, s.deep, &path);         // and from then on it is the file that was read
    CHECK(f != nullptr);
    if (f) { fputs("second\n", f); fclose(f); }
    CHECK_STR(get(s.deep + "set.cfg"), "second\n");
}

UNIT_TEST(config_write_over_a_file_that_cannot_be_written_goes_to_the_settings_directory) {
    if (superuser()) return;
    Stand s;
    const std::vector<std::string> dirs = { s.a, s.b, s.user };
    put(s.b + "set.cfg", "shipped\n", 0400);
    bool w = true;
    const std::string read = v2_config_find_in("set.cfg", dirs, &w);
    CHECK_STR(read, s.b + "set.cfg");
    CHECK(!w);
    std::string path;
    FILE* f = v2_config_open_for_write_in("set.cfg", read, s.user, &path);
    CHECK(f != nullptr);
    if (f) { fputs("the player's\n", f); fclose(f); }
    CHECK_STR(path, s.user + "set.cfg");
    CHECK_STR(get(s.b + "set.cfg"), "shipped\n");                            // left as it was
    CHECK_STR(v2_config_find_in("set.cfg", dirs, &w), s.user + "set.cfg");   // the next start reads the player's
    CHECK(w);
}

UNIT_TEST(config_write_without_a_settings_directory) {
    Stand s;
    const std::string work = s.root + "/work";
    mkdir(work.c_str(), 0700);
    char keep[4096];
    if (!getcwd(keep, sizeof keep) || chdir(work.c_str()) != 0) { CHECK(false); return; }
    std::string path;
    FILE* f = v2_config_open_for_write_in("set.cfg", "", "", &path);         // none was read, no directory is named: the working directory
    CHECK(f != nullptr);
    if (f) { fputs("here\n", f); fclose(f); }
    CHECK_STR(path, "set.cfg");
    CHECK_STR(get(work + "/set.cfg"), "here\n");
    if (chdir(keep) != 0) CHECK(false);
    if (superuser()) return;
    put(s.a + "set.cfg", "shipped\n", 0400);
    f = v2_config_open_for_write_in("set.cfg", s.a + "set.cfg", "", &path);  // a file that cannot be written and nowhere else to go
    CHECK(f == nullptr);
    if (f) fclose(f);
    CHECK_STR(get(s.a + "set.cfg"), "shipped\n");
}
#endif
