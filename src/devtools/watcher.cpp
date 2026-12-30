// SPDX-License-Identifier: GPL-3.0-or-later

#include "devtools/watcher.h"

namespace idw::devtools {
namespace {

namespace fs = std::filesystem;

bool ignored_name(const std::wstring& name) {
  return name == L".git" || name == L"node_modules" || name == L"_build" || name == L"_deps" ||
         name == L"build" || name == L".build" || name == L".swiftpm" || name == L"DerivedData" ||
         name.rfind(L"._", 0) == 0 || name.ends_with(L".part") || name.ends_with(L".tmp");
}

}  // namespace

FileWatcher::FileWatcher(fs::path target) : target_(std::move(target)) { reset(); }

std::map<std::wstring, FileWatcher::Entry> FileWatcher::snapshot() const {
  std::map<std::wstring, Entry> out;
  std::error_code ec;
  if (!fs::exists(target_, ec)) return out;

  const auto record = [&](const fs::path& p) {
    std::error_code e1, e2;
    const auto sz = fs::file_size(p, e1);
    const auto ft = fs::last_write_time(p, e2);
    if (e1 || e2) return;
    out[p.wstring()] = {static_cast<int64_t>(ft.time_since_epoch().count()), sz};
  };

  if (fs::is_regular_file(target_, ec)) {
    record(target_);
    return out;
  }
  if (!fs::is_directory(target_, ec)) return out;

  fs::recursive_directory_iterator it(target_, fs::directory_options::skip_permission_denied, ec);
  fs::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::wstring name = it->path().filename().wstring();
    if (ignored_name(name)) {
      if (it->is_directory(ec)) it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec)) record(it->path());
  }
  return out;
}

void FileWatcher::reset() { last_ = snapshot(); }

bool FileWatcher::poll_changed() {
  auto now = snapshot();
  if (now == last_) return false;
  last_.swap(now);
  return true;
}

}  // namespace idw::devtools
