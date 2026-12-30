// SPDX-License-Identifier: GPL-3.0-or-later

// Direct app builder for Density (`density dev build`, `density dev run`, `density dev status`).
// Supports:
//  - Swift/SwiftUI/UIKit projects (Package.swift + Sources/) via local swiftc + iPhoneOS.sdk,
//    or remote macOS host via ssh (--remote user@host).
//  - Objective-C/C projects via bundled llvm-mingw (clang + ld.lld) with synthetic TBD stubs.
//  - Prebuilt .app, .xcarchive, and .ipa artifacts (pass-through).
#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include "cli/session.h"

namespace idw::devtools::builder {

enum class ProjectKind { kUnknown, kPrebuilt, kSwift, kObjC };

struct ProjectInfo {
  ProjectKind kind = ProjectKind::kUnknown;
  std::filesystem::path root;
  std::string name;
  std::string bundle_id;
  std::string min_ios = "17.0";
  std::filesystem::path info_plist;
  std::vector<std::filesystem::path> sources;
};

struct Toolchain {
  std::filesystem::path swiftc;
  std::filesystem::path ios_sdk;
  std::filesystem::path swift_res;
  std::filesystem::path clang;
  std::filesystem::path lld;
  std::filesystem::path lldb;
  std::filesystem::path ssh;
  std::filesystem::path wsl;
};

struct BuildOptions {
  std::filesystem::path path = L".";
  std::filesystem::path out_dir;     // defaults to <path>/build
  std::filesystem::path sdk;         // optional override for iPhoneOS.sdk
  std::filesystem::path swiftc;      // optional override for swiftc.exe
  std::filesystem::path clang_dir;   // optional override for clang/ld.lld bin dir
  std::string remote_mac;            // optional user@host for remote Xcode/Swift build
  std::string bundle_id;             // optional override
  bool release = false;
};

struct BuildResult {
  bool ok = false;
  ProjectKind kind = ProjectKind::kUnknown;
  std::filesystem::path artifact;    // resulting .app, .xcarchive, or .ipa
  std::string name;
  std::string bundle_id;
  std::string log;
  std::string error;
};

Toolchain detect_toolchain(const Places& places, const BuildOptions& opt = {});
ProjectInfo inspect_project(const std::filesystem::path& path);
BuildResult build_project(const Places& places, const BuildOptions& opt);
std::string status_json(const Places& places, const Toolchain& tc, bool ios_running);
std::string status_text(const Places& places, const Toolchain& tc, bool ios_running);

}  // namespace idw::devtools::builder
