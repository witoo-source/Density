// SPDX-License-Identifier: GPL-3.0-or-later

// What the command line and the control window share: where things are, and the talk with a running
// session.
#pragma once
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "base/control_link.h"

namespace idw {

inline std::string to_utf8(const std::wstring& s) {
  std::string out(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr)), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
  return out;
}
inline std::wstring to_wide(const std::string& s) {
  std::wstring out(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()));
  return out;
}

// One word of a command line.
inline std::wstring quoted(const std::wstring& word) {
  std::wstring out = L"\"";
  size_t slashes = 0;
  for (const wchar_t c : word) {
    if (c == L'"') out.append(slashes + 1, L'\\');
    slashes = c == L'\\' ? slashes + 1 : 0;
    out += c;
  }
  return out.append(slashes, L'\\') + L'"';
}

// Paths of iOS are longer than Windows takes in the usual way.
inline std::filesystem::path any_length(const std::filesystem::path& p) {
  std::error_code error;
  const std::wstring full = std::filesystem::absolute(p, error).lexically_normal().wstring();
  return full.compare(0, 2, L"\\\\") ? L"\\\\?\\" + full : full;
}

struct Places {
  std::filesystem::path bin;   // the programs; in the finished app (scripts/package.ps1) the window is above them
  std::filesystem::path home;  // what the user has chosen, and the systems unless they are elsewhere (cli/systems.h)
  std::filesystem::path root, log;

  // The root is for the caller to set.
  Places() {
    namespace fs = std::filesystem;
    std::wstring name(32768, 0);
    name.resize(GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size())));
    bin = fs::path(name).parent_path();
    std::error_code error;
    if (fs::exists(bin / L"bin" / L"density.exe", error) || fs::exists(bin / L"bin" / L"ibolo64.exe", error)) bin /= L"bin";
    home = variable(L"IBOLO64_HOME");  // for tests
    if (home.empty()) home = fs::path(variable(L"USERPROFILE")) / L"iBolo64";
  }
  // Something that goes with the programs: beside them, or where the project's scripts leave it.
  std::filesystem::path part(const std::wstring& name) const {
    std::error_code error;
    if (std::filesystem::exists(bin / name, error)) return bin / name;
    const std::filesystem::path project = bin.parent_path().parent_path();  // they are in _build/NAME
    if (name == L"fwprep.exe") return project / L"_build" / L"fwprep" / name;
    if (name == L"ibolo64-register.dylib") return project / L"_build" / L"register" / name;
    return project / L"_deps" / name;
  }
  void set_root(const std::filesystem::path& to) {
    std::error_code error;
    root = std::filesystem::absolute(to, error);
    if (!root.has_filename()) root = root.parent_path();
    log = root.parent_path() / L"ios.log";
  }
  // Of iDroid's installer, a program in iOS: it installs what it finds there (see src/fwprep/installapp.go).
  std::filesystem::path inbox() const { return root / L"private/var/mobile/Media/iDroidInbox"; }
  // The apps that it has not taken yet, in the order they came.
  std::vector<std::filesystem::path> waiting_apps() const {
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(inbox(), error)) {
      const std::wstring key = entry.path().filename().wstring();
      if (key.find(L'.') != std::wstring::npos) continue;  // its own, or not complete
      std::error_code gone;
      for (const auto& app : fs::directory_iterator(entry.path() / L"Payload", gone)) out.push_back(app.path().stem());
    }
    return out;
  }

 private:
  static std::wstring variable(const wchar_t* name) {
    std::wstring out(32768, 0);
    out.resize(GetEnvironmentVariableW(name, out.data(), static_cast<DWORD>(out.size())));
    return out;
  }
};

class Session {
 public:
  // `patience`: milliseconds to wait for another that is connected.
  explicit Session(const std::filesystem::path& root, DWORD patience = 30000) {
    const std::wstring name = control_link::pipe_name(root.c_str());
    if (name.empty()) return;
    const ULONGLONG began = GetTickCount64();
    do {
      pipe_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                          SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
      busy_ = !runs() && GetLastError() == ERROR_PIPE_BUSY;
      if (busy_ && !WaitNamedPipeW(name.c_str(), std::min<DWORD>(patience, 1000))) Sleep(10);
    } while (busy_ && GetTickCount64() - began < patience);
  }
  ~Session() {
    if (runs()) CloseHandle(pipe_);
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  bool runs() const { return pipe_ != INVALID_HANDLE_VALUE; }
  bool busy() const { return busy_; }
  bool ask(const std::vector<std::string>& words, std::string* answer) {
    std::string request;
    for (const std::string& w : words) request += w + '\0';
    if (!control_link::send(pipe_, request) || !control_link::receive(pipe_, answer) || answer->empty()) {
      *answer = "iOS has ended";
      return false;
    }
    const bool done = answer->front() == control_link::kDone;
    answer->erase(0, 1);
    return done;
  }

 private:
  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  bool busy_ = false;
};

}  // namespace idw
