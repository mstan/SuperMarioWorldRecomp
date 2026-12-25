#include "smw_launcher_data.h"
#include "host_paths.h"
#include "mod_runtime.h"
#include "recomp_launcher.h"
#include "rom_identity.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
constexpr char kPackages[] = "mods/preloaded/packages";
constexpr char kShipped[] = "mods/shipped-packages.txt";
std::string smash64_rom, msu1_pack;
#ifdef __linux__
bool appimage_replaced, had_appimage;
std::string appimage;
#endif

fs::path data_folder() {
  const char *folder = std::getenv("RECOMPLAUNCHER_DATA");
  if (!folder || !*folder) return {};
  fs::path path = fs::u8path(folder);
  return path.is_absolute() ? path : fs::path();
}

std::string read(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path &path, const std::string &bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
  out.close();
  if (!out) throw std::runtime_error("Cannot write " + path.u8string());
}

/* A file or folder of the release: beside the program, beside its AppImage, or
 * at the top of an unpacked AppImage, whose program is in usr/bin. */
fs::path shipped_path(const char *leaf, const fs::path &data) {
  std::vector<fs::path> places;
  char path[4096];
  if (snesrecomp_install_dir_path(leaf, path, sizeof(path))) places.push_back(fs::u8path(path));
  if (snesrecomp_exe_dir_path(leaf, path, sizeof(path))) places.push_back(fs::u8path(path));
#ifdef __linux__
  if (snesrecomp_install_dir_path("../../", path, sizeof(path))) places.push_back(fs::u8path(path) / leaf);
#endif
  std::error_code ec;
  for (const fs::path &place : places)
    if (fs::exists(place, ec) && !fs::equivalent(place, data / leaf, ec)) return place;
  return {};
}

/* The host reads its mod catalog and the player's choices from one folder.
 * Keep the packages there the same as the shipped ones: copy what changed, and
 * remove what an update no longer ships. Packages the player added and
 * state.toml are not in the list, so they stay. */
void stage_packages(const fs::path &data) {
  const fs::path from = shipped_path(kPackages, data), to = data / kPackages;
  if (from.empty()) return;
  std::set<std::string> shipped;
  for (const auto &entry : fs::recursive_directory_iterator(from)) {
    if (!entry.is_regular_file()) continue;
    const std::string name = entry.path().lexically_relative(from).generic_u8string();
    const std::string bytes = read(entry.path());
    const fs::path target = to / fs::u8path(name);
    if (!fs::exists(target) || read(target) != bytes) write(target, bytes);
    shipped.insert(name);
  }
  std::string list;
  for (const std::string &name : shipped) list += name + "\n";
  const std::string previous = read(data / kShipped);
  if (previous == list) return;
  for (size_t at = 0, end; (end = previous.find('\n', at)) != std::string::npos; at = end + 1) {
    const std::string name = previous.substr(at, end - at);
    const fs::path relative = fs::u8path(name).lexically_normal();
    if (shipped.count(name) || relative.empty() || relative.is_absolute() ||
        *relative.begin() == "..") continue;
    std::error_code ec;
    fs::path old = to / relative;
    fs::remove(old, ec);
    /* Only folders this leaves empty. */
    for (old = old.parent_path(); old != to && fs::is_empty(old, ec) && !ec; old = old.parent_path())
      fs::remove(old, ec);
  }
  write(data / kShipped, list);
}

/* The shared host writes logs, rom.cfg, key bindings and replays beside the
 * file APPIMAGE names, and beside the program without it. An unpacked AppImage
 * has none, so they would land in usr/bin, which an update replaces. */
void write_beside(const fs::path &data) {
#ifdef __linux__
  const char *current = std::getenv("APPIMAGE");
  had_appimage = current != nullptr;
  appimage = current ? current : "";
  char name[1024];
  if (!snesrecomp_exe_basename(name, sizeof(name))) return;
  appimage_replaced = setenv("APPIMAGE", (data / name).c_str(), 1) == 0;
#else
  (void)data;
#endif
}

/* `--name=value` or, for --game, `--name value`. */
bool take(const char *name, int &i, int argc, char **argv, bool separate, std::string &out) {
  const size_t size = std::strlen(name);
  if (std::strncmp(argv[i], name, size)) return false;
  const char *value;
  if (argv[i][size] == '=') value = argv[i] + size + 1;
  else if (separate && !argv[i][size] && i + 1 < argc) value = argv[++i];
  else return false;
  char absolute[4096];
  out = snesrecomp_abspath(value, absolute, sizeof(absolute)) ? absolute : value;
  return true;
}
}

extern "C" int SmwLauncherPrepare(int *argc, char ***argv, const char *sha256_hex,
                                  const char *display_name) {
  static std::vector<std::string> text;
  static std::vector<char *> arguments;
  std::string game;
  bool have_game = false, have_config = false;
  std::vector<std::string> kept;
  for (int i = 0; i < *argc; ++i) {
    if (i && take("--game", i, *argc, *argv, true, game)) { have_game = true; continue; }
    if (i && (take("--smash64-rom", i, *argc, *argv, false, smash64_rom) ||
              take("--msu1", i, *argc, *argv, false, msu1_pack))) continue;
    have_config |= i && !std::strcmp((*argv)[i], "--config");
    kept.push_back((*argv)[i]);
  }
  if (have_game) {
    SnesRomFacts facts;
    char why[2048] = {0};
    if (snes_rom_identity_check_file(game.c_str(), nullptr, 0, sha256_hex, display_name, nullptr,
                                     &facts, why, sizeof(why)) != kSnesRom_Ok) {
      std::fprintf(stderr, "%s\n%s\n", game.c_str(), why);
      return SMW_EXIT_WRONG_ROM;
    }
    kept.push_back("--rom");
    kept.push_back(game);
  }
  const fs::path data = data_folder();
  if (!data.empty()) {
    try {
      fs::create_directories(data);
      stage_packages(data);
      const fs::path config = data / "config.ini";
      if (!fs::exists(config)) {
        const fs::path shipped = shipped_path("config.ini", data);
        if (!shipped.empty()) write(config, read(shipped));
      }
      fs::current_path(data);
      if (!have_config) {
        kept.push_back("--config");
        kept.push_back(config.u8string());
      }
      /* The host puts keybinds.ini beside the program named here. */
      if (!kept.empty()) kept[0] = (data / fs::u8path(kept[0]).filename()).u8string();
      write_beside(data);
    } catch (const std::exception &e) {
      std::fprintf(stderr, "Cannot use the data folder %s: %s\n", data.u8string().c_str(), e.what());
      return SMW_EXIT_NO_DATA_FOLDER;
    }
  } else if (!have_game && kept.size() == (size_t)*argc) {
    return 0;
  }
  text = std::move(kept);
  arguments.clear();
  for (std::string &argument : text) arguments.push_back(&argument[0]);
  *argc = (int)arguments.size();
  arguments.push_back(nullptr);
  *argv = arguments.data();
  return 0;
}

extern "C" void SmwLauncherApplyModFiles(void) {
  const RecompLauncherCModProvider *mods = snes_mod_runtime_launcher_provider_c();
  if (!mods || !mods->feature_resource_set_path) return;
  if (!smash64_rom.empty())
    mods->feature_resource_set_path(mods->ctx, "super-mario-world.smash64.captain-falcon",
                                    "captain-falcon", "smash64-us-v10", smash64_rom.c_str());
  if (!msu1_pack.empty())
    mods->feature_resource_set_path(mods->ctx, "super-mario-world.enhancement.msu1",
                                    "msu1", "music_pack", msu1_pack.c_str());
}

extern "C" void SmwLauncherShutdown(void) {
#ifdef __linux__
  if (!appimage_replaced) return;
  appimage_replaced = false;
  if (had_appimage) setenv("APPIMAGE", appimage.c_str(), 1);
  else unsetenv("APPIMAGE");
#endif
}
