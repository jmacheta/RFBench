// Plugin search: the default directories and the order of loading.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/plugin_search.hpp"
#include "rfbench/plugins.hpp"

namespace {

namespace fs = std::filesystem;

// The installation's plugin directory of the build tree, where the sim module is.
fs::path const build_tree_directory = fs::path{RFBENCH_SIM_PLUGIN_PATH}.parent_path();

/**
 * Creates an empty file, and its directory when needed.
 *
 * @param path the file
 */
void touch(fs::path const &path) {
  fs::create_directories(path.parent_path());
  std::ofstream{path};
}

} // namespace

TEST(PluginSearch, DefaultDirectoriesUseXdgDataHome) {
  setenv("XDG_DATA_HOME", "/data", 1);
  auto const directories = rfbench::default_plugin_directories();
  ASSERT_EQ(directories.size(), 2U);
  EXPECT_EQ(fs::weakly_canonical(directories[0]), fs::weakly_canonical(build_tree_directory));
  EXPECT_EQ(directories[1], fs::path{"/data/rfbench/plugins"});
}

TEST(PluginSearch, DefaultDirectoriesFallBackToHome) {
  setenv("HOME", "/home/someone", 1);
  for(char const *xdg : {"relative/dir", ""}) {
    setenv("XDG_DATA_HOME", xdg, 1);
    EXPECT_EQ(rfbench::default_plugin_directories().back(), fs::path{"/home/someone/.local/share/rfbench/plugins"}) << xdg;
  }
  unsetenv("XDG_DATA_HOME");
  EXPECT_EQ(rfbench::default_plugin_directories().back(), fs::path{"/home/someone/.local/share/rfbench/plugins"});
}

TEST(PluginSearch, LoadsMatchingFilesInOrder) {
  fs::path const root = fs::temp_directory_path() / ("rfbench_search_" + std::to_string(getpid()));
  fs::remove_all(root);
  for(char const *name : {"rfbench_plugin_b.so", "rfbench_plugin_a.so", "other.so", "rfbench_plugin_c.txt", "plugin_d.so"}) {
    touch(root / "one" / name);
  }
  fs::create_directories(root / "one" / "rfbench_plugin_dir.so"); // not a regular file
  touch(root / "three" / "rfbench_plugin_a.so");

  auto const before = rfbench::plugin_errors().size();
  std::vector<fs::path> const directories{root / "one", root / "missing", root / "three"};
  rfbench::load_plugins(directories);
  auto const errors = rfbench::plugin_errors();
  fs::remove_all(root);

  ASSERT_EQ(errors.size(), before + 3);
  EXPECT_TRUE(errors[before].starts_with((root / "one" / "rfbench_plugin_a.so").string() + ": ")) << errors[before];
  EXPECT_TRUE(errors[before + 1].starts_with((root / "one" / "rfbench_plugin_b.so").string() + ": ")) << errors[before + 1];
  EXPECT_TRUE(errors[before + 2].starts_with((root / "three" / "rfbench_plugin_a.so").string() + ": ")) << errors[before + 2];
}
