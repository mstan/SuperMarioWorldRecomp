#include "smw_launcher_data.h"
#include "host_paths.h"
#include "mod_runtime.h"
#include "recomp_launcher.h"
#include "rom_identity.h"
#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
static fs::path program;
static std::string checked;
static std::map<std::string, std::string> resources;

/* The shared host's side, without a ROM or a mod catalog. */
extern "C" int snesrecomp_abspath(const char *path, char *out, size_t size) {
  return snprintf(out, size, "%s", fs::absolute(fs::u8path(path)).u8string().c_str()) < (int)size;
}
extern "C" int snesrecomp_install_dir_path(const char *leaf, char *out, size_t size) {
  return snprintf(out, size, "%s", (program / leaf).u8string().c_str()) < (int)size;
}
extern "C" int snesrecomp_exe_dir_path(const char *leaf, char *out, size_t size) {
  const char *image = std::getenv("APPIMAGE");
  const fs::path folder = image && *image ? fs::u8path(image).parent_path() : program;
  return snprintf(out, size, "%s", (folder / leaf).u8string().c_str()) < (int)size;
}
extern "C" int snesrecomp_exe_basename(char *out, size_t size) {
  return snprintf(out, size, "smw") < (int)size;
}
extern "C" SnesRomVerdict snes_rom_identity_check_file(
    const char *path, const SnesRomRevision *, int, const char *, const char *,
    const char *, SnesRomFacts *, char *why, size_t size) {
  checked = path;
  snprintf(why, size, "wrong");
  return fs::path(path).filename() == "good.sfc" ? kSnesRom_Ok : kSnesRom_Wrong;
}
static int set_path(void *, const char *package, const char *, const char *resource, const char *path) {
  resources[std::string(package) + "/" + resource] = path;
  return 1;
}
extern "C" const RecompLauncherCModProvider *snes_mod_runtime_launcher_provider_c(void) {
  static RecompLauncherCModProvider provider = {};
  provider.feature_resource_set_path = set_path;
  return &provider;
}

static std::string read(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}
static void write(const fs::path &path, const std::string &text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}
static void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  if (value.empty()) unsetenv(name);
  else setenv(name, value.c_str(), 1);
#endif
}
static std::string env(const char *name) {
  const char *value = std::getenv(name);
  return value ? value : "";
}
static int prepare(std::vector<std::string> in, std::vector<std::string> &out) {
  std::vector<char *> argv;
  for (auto &argument : in) argv.push_back(&argument[0]);
  int argc = (int)argv.size();
  argv.push_back(nullptr);
  char **args = argv.data();
  const int code = SmwLauncherPrepare(&argc, &args, "", "Super Mario World");
  assert(code || !args[argc]);
  out.assign(args, args + argc);
  return code;
}

int main() {
  const fs::path root = fs::temp_directory_path() / ("smw-launcher-test-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root / "start");
  const fs::path before = fs::current_path();
  fs::current_path(root / "start");
  const fs::path install = root / "install", data = root / "data";
  const fs::path packages = data / "mods/preloaded/packages";
  program = install;
  set_env("APPIMAGE", "");
  using Args = std::vector<std::string>;
  Args out;

  // Without the new arguments and the data folder, nothing changes.
  const Args plain = {"smw", "--launcher", "--config", "a.ini", "game.sfc"};
  for (const char *folder : {"", "relative"}) {
    set_env("RECOMPLAUNCHER_DATA", folder);
    assert(prepare(plain, out) == 0 && out == plain);
    assert(env("APPIMAGE").empty() && fs::is_empty(root / "start"));
  }
  SmwLauncherApplyModFiles();
  assert(resources.empty());
  set_env("RECOMPLAUNCHER_DATA", "");

  // --game, both spellings, made absolute and checked.
  const std::string good = (fs::current_path() / "good.sfc").u8string();
  assert(prepare({"smw", "--game=good.sfc", "--launcher"}, out) == 0);
  assert((out == Args{"smw", "--launcher", "--rom", good}) && checked == good);
  assert(prepare({"smw", "--game", "good.sfc"}, out) == 0 && (out == Args{"smw", "--rom", good}));
  assert(prepare({"smw", "--game=other.sfc"}, out) == SMW_EXIT_WRONG_ROM);
  // Not ours: left for the host to refuse.
  assert(prepare({"smw", "--games=1", "--game"}, out) == 0 && (out == Args{"smw", "--games=1", "--game"}));

  // The launcher's folder: settings, shipped packages and paths.
  write(install / "config.ini", "[General]\n");
  write(install / "mods/preloaded/packages/one/1.0/manifest.toml", "one");
  write(install / "mods/preloaded/packages/two/1.0/manifest.toml", "two");
  set_env("RECOMPLAUNCHER_DATA", data.u8string());
  assert(prepare({"bin/smw", "--msu1=music", "--smash64-rom=smash.z64"}, out) == 0);
  assert((out == Args{(data / "smw").u8string(), "--config", (data / "config.ini").u8string()}));
  assert(fs::equivalent(fs::current_path(), data));
  assert(read(data / "config.ini") == "[General]\n");
  assert(read(packages / "one/1.0/manifest.toml") == "one");
  SmwLauncherApplyModFiles();
  assert(resources.size() == 2);
  assert(resources["super-mario-world.enhancement.msu1/music_pack"] ==
         (root / "start" / "music").u8string());
  assert(resources["super-mario-world.smash64.captain-falcon/smash64-us-v10"] ==
         (root / "start" / "smash.z64").u8string());
#ifdef __linux__
  // What the host writes goes to the folder; a restart starts the program.
  assert(env("APPIMAGE") == (data / "smw").u8string());
#endif
  SmwLauncherShutdown();
  assert(env("APPIMAGE").empty());

  // An update: changed and dropped packages follow, the player's files stay.
  write(data / "config.ini", "mine");
  write(data / "mods/preloaded/state.toml", "choices");
  write(packages / "added/1.0/manifest.toml", "added");
  write(install / "mods/preloaded/packages/one/1.0/manifest.toml", "newer");
  fs::remove_all(install / "mods/preloaded/packages/two");
  assert(prepare({"smw", "--config", "b.ini"}, out) == 0);
  assert((out == Args{(data / "smw").u8string(), "--config", "b.ini"}));
  assert(read(packages / "one/1.0/manifest.toml") == "newer");
  assert(!fs::exists(packages / "two"));
  assert(read(packages / "added/1.0/manifest.toml") == "added");
  assert(read(data / "mods/preloaded/state.toml") == "choices");
  assert(read(data / "config.ini") == "mine");
  SmwLauncherShutdown();

#ifdef __linux__
  // An unpacked AppImage: the program is in usr/bin, its files at the top.
  const fs::path unpacked = root / "unpacked";
  fs::create_directories(unpacked / "usr/bin");
  write(unpacked / "config.ini", "top");
  write(unpacked / "mods/preloaded/packages/one/1.0/manifest.toml", "top");
  program = unpacked / "usr/bin";
  set_env("RECOMPLAUNCHER_DATA", (root / "data2").u8string());
  assert(prepare({"smw"}, out) == 0);
  assert(read(root / "data2/config.ini") == "top");
  assert(read(root / "data2/mods/preloaded/packages/one/1.0/manifest.toml") == "top");
  SmwLauncherShutdown();
  // A mounted one: its files are beside the AppImage.
  const std::string image = (install / "smw.AppImage").u8string();
  program = root / "mount/usr/bin";
  fs::create_directories(program);
  set_env("APPIMAGE", image);
  set_env("RECOMPLAUNCHER_DATA", (root / "data3").u8string());
  assert(prepare({"smw"}, out) == 0);
  assert(env("APPIMAGE") == (root / "data3/smw").u8string());
  assert(read(root / "data3/mods/preloaded/packages/one/1.0/manifest.toml") == "newer");
  SmwLauncherShutdown();
  assert(env("APPIMAGE") == image);
#endif

  // A folder that can't be used is an error of its own.
  write(root / "file", "");
  set_env("RECOMPLAUNCHER_DATA", (root / "file").u8string());
  assert(prepare({"smw"}, out) == SMW_EXIT_NO_DATA_FOLDER);

  fs::current_path(before);
  fs::remove_all(root);
}
