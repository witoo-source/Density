// SPDX-License-Identifier: GPL-3.0-or-later

// Swift iOS app project generator for `density dev new`.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace idw::devtools::scaffold {

struct Options {
  std::string name;         // Swift module / product name (e.g. "MyApp")
  std::string bundle_id;    // e.g. "com.example.myapp"
  std::string tmpl = "swiftui";  // "swiftui" or "uikit"
  std::string min_ios = "17.0";
  std::filesystem::path dir;     // destination folder (defaults to ./<name>)
  bool force = false;
};

struct Result {
  bool ok = false;
  std::filesystem::path dir;
  std::vector<std::string> files;
  std::string error;
};

Result create_app(const Options& options);

}  // namespace idw::devtools::scaffold
