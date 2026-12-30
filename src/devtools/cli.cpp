// SPDX-License-Identifier: GPL-3.0-or-later

#include "devtools/cli.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "devtools/builder.h"
#include "devtools/json.h"
#include "devtools/port_forward.h"
#include "devtools/preview_server.h"
#include "devtools/scaffold.h"
#include "devtools/watcher.h"

namespace idw::devtools::cli {
namespace {

namespace fs = std::filesystem;

constexpr char kDevUsage[] =
    "Density DevTools CLI\n"
    "\n"
    "usage: density [--system NAME | --root DIRECTORY] dev COMMAND...\n"
    "\n"
    "  status [--json]                               show toolchain & iOS instance status\n"
    "  new NAME [DIR] [--bundle-id ID]               create a Swift iOS app project structure\n"
    "                 [--template swiftui|uikit] [--ios VER] [--force] [--json]\n"
    "  build [PATH] [--out DIR] [--sdk PATH]         build Swift/Obj-C project to arm64 iPhoneOS .app\n"
    "               [--swiftc PATH] [--clang DIR] [--release] [--json]\n"
    "  install APP [--launch] [--json]               install .ipa, .app, or .xcarchive (ad-hoc signed)\n"
    "  run [PATH] [--watch] [--no-preview]           auto-build, install, and launch; --watch opens Live\n"
    "             [--port 7070] [--no-open]          Preview Studio and reloads automatically on save\n"
    "             [--build-cmd CMD] [--sdk PATH] [--bundle-id ID] [--env K=V] [--json]\n"
    "  launch BUNDLE_ID [--wait-debugger]            launch an installed app via density-devagent\n"
    "                   [--terminate] [--args ...] [--env K=V] [--json]\n"
    "  terminate BUNDLE_ID [--json]                  terminate an app\n"
    "  uninstall BUNDLE_ID [--json]                  unregister a user app\n"
    "  apps [--json]                                 list installed apps\n"
    "  openurl URL [--json]                          open URL or deep link in iOS\n"
    "  debug TARGET [--launch] [--port N]            attach LLVM LLDB / lldb-dap via gdb-remote stub\n"
    "               [--symbols PATH.dSYM] [--dap] [--no-lldb] [--json]\n"
    "  logs [--tail N] [--follow] [--filter TEXT]    view or stream iOS runtime logs\n"
    "  crashes [--latest] [--json]                   list structured JSON crash reports\n"
    "  preview [PATH] [--port 7070] [--build-cmd CMD] [--bundle-id ID] [--no-open]\n"
    "                                                launch Live Preview studio on http://127.0.0.1:PORT\n"
    "  forward LOCAL:[HOST:]REMOTE                   TCP loopback relay (for Metro / Flutter VM Service)\n"
    "  sign APP                                      info / ad-hoc signing check via fwprep\n"
    "  auth                                          explain Apple ID / iCloud signing requirements\n";

constexpr wchar_t kInstaller[] = L"idroid-installd";
constexpr wchar_t kRegister[] = L"ibolo64-register.dylib";
constexpr wchar_t kDevAgent[] = L"density-devagent";

void out_line(const std::string& s) {
  const HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  DWORD mode, done;
  const std::string line = s + "\n";
  if (GetConsoleMode(h, &mode)) {
    const std::wstring w = to_wide(line);
    WriteConsoleW(h, w.data(), static_cast<DWORD>(w.size()), &done, nullptr);
  } else {
    WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &done, nullptr);
  }
}

int err_line(const std::string& s, int code = 1) {
  const HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
  DWORD done;
  const std::string line = "density dev: " + s + "\n";
  WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &done, nullptr);
  return code;
}

bool has_flag(const std::vector<std::wstring>& args, const wchar_t* flag) {
  return std::find(args.begin(), args.end(), flag) != args.end();
}

std::wstring new_key() {
  SYSTEMTIME t{};
  GetSystemTime(&t);
  wchar_t out[64];
  swprintf(out, 64, L"%04u%02u%02u-%02u%02u%02u%03u-%lu",
           t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, GetCurrentProcessId());
  return out;
}

fs::path find_devagent_binary(const Places& places) {
  std::error_code ec;
  if (fs::exists(places.bin / kDevAgent, ec)) return places.bin / kDevAgent;
  const fs::path project = places.bin.parent_path().parent_path();
  const fs::path built = project / L"_build" / L"devagent" / kDevAgent;
  if (fs::exists(built, ec)) return built;
  return {};
}

bool ensure_devagent_installed(const Places& places) {
  const fs::path src = find_devagent_binary(places);
  if (src.empty()) return false;
  std::error_code ec;
  const fs::path dst = places.root / L"usr/libexec" / kDevAgent;
  const fs::path plist_dir = places.root / L"private/var/idroid/LaunchDaemons";
  const fs::path plist_path = plist_dir / L"io.density.devagent.plist";
  fs::create_directories(dst.parent_path(), ec);
  fs::create_directories(plist_dir, ec);
  fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
  constexpr char kPlist[] =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
      "<plist version=\"1.0\"><dict>\n"
      "<key>Label</key><string>io.density.devagent</string>\n"
      "<key>ProgramArguments</key><array><string>/usr/libexec/density-devagent</string></array>\n"
      "<key>UserName</key><string>mobile</string>\n"
      "<key>RunAtLoad</key><true/>\n"
      "<key>KeepAlive</key><true/>\n"
      "<key>ProcessType</key><string>Interactive</string>\n"
      "</dict></plist>\n";
  std::ofstream out(plist_path, std::ios::binary | std::ios::trunc);
  if (out) out.write(kPlist, sizeof(kPlist) - 1);
  return true;
}

bool run_agent_job(const Places& places, const std::string& payload, std::string* reply, std::string* error,
                   DWORD timeout_ms = 20000) {
  ensure_devagent_installed(places);
  const fs::path base = places.root / L"private/var/mobile/Library/DensityDevAgent";
  const fs::path queue = base / L"queue";
  const fs::path results = base / L"results";
  std::error_code ec;
  fs::create_directories(queue, ec);
  fs::create_directories(results, ec);
  const std::wstring key = new_key();
  const fs::path part = queue / (key + L".part");
  const fs::path job = queue / key;
  const fs::path res = results / key;
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (error) *error = "cannot write devagent queue file";
      return false;
    }
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
  }
  fs::rename(part, job, ec);
  if (ec) {
    if (error) *error = "cannot submit devagent job";
    return false;
  }
  const ULONGLONG start = GetTickCount64();
  while (GetTickCount64() - start < timeout_ms) {
    if (fs::exists(res, ec)) {
      std::ifstream in(res, std::ios::binary);
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      in.close();
      fs::remove(res, ec);
      if (text.empty()) {
        if (error) *error = "empty devagent response";
        return false;
      }
      const bool ok = text[0] == '+';
      if (reply) *reply = text.substr(1);
      if (!ok && error) *error = text.substr(1);
      return ok;
    }
    Sleep(100);
  }
  fs::remove(job, ec);
  if (error) *error = "density-devagent did not respond (restart iOS after adding devagent)";
  return false;
}

bool install_package(const Places& places, const fs::path& app, bool wait, std::string* bundle_id, std::string* error) {
  const fs::path tool = places.part(L"fwprep.exe");
  const fs::path service = places.part(kInstaller);
  const fs::path lib = places.part(kRegister);
  std::error_code ec;
  if (!fs::exists(tool, ec) || !fs::exists(service, ec) || !fs::exists(lib, ec)) {
    if (error) *error = "missing fwprep.exe, idroid-installd, or ibolo64-register.dylib";
    return false;
  }
  const std::wstring key = new_key();
  std::wstring cmd = quoted(tool) + L" install-app -root " + quoted(places.root) + L" -service " + quoted(service) +
                     L" -library " + quoted(lib) + L" -key " + key + (wait ? L" -tracked " : L" ") + quoted(app);
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  CreatePipe(&rd, &wr, &sa, 0);
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = wr;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(tool.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    CloseHandle(rd);
    CloseHandle(wr);
    if (error) *error = "cannot start fwprep.exe";
    return false;
  }
  CloseHandle(wr);
  std::string captured;
  char buf[1024];
  DWORD got = 0;
  while (ReadFile(rd, buf, sizeof buf, &got, nullptr) && got) captured.append(buf, got);
  CloseHandle(rd);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (code != 0) {
    while (!captured.empty() && (captured.back() == '\n' || captured.back() == '\r')) captured.pop_back();
    if (error) *error = captured.empty() ? "fwprep install-app failed" : captured;
    return false;
  }
  // fwprep prints: "AppName (com.example.id)\n"
  const size_t open = captured.rfind('(');
  const size_t close = captured.rfind(')');
  if (bundle_id && open != std::string::npos && close != std::string::npos && close > open + 1) {
    *bundle_id = captured.substr(open + 1, close - open - 1);
  }
  if (!wait) return true;
  const fs::path result = places.inbox() / L".results" / key;
  const fs::path job = places.root / L"private/var/idroid/install-jobs" / key;
  const ULONGLONG began = GetTickCount64();
  while (GetTickCount64() - began < 180000) {
    std::ifstream in(result, std::ios::binary);
    std::string stage, detail;
    if (std::getline(in, stage)) {
      std::getline(in, detail, '\0');
      in.close();
      if (stage == "installed") {
        fs::remove(result, ec);
        fs::remove(job, ec);
        return true;
      }
      if (stage == "invalid" || stage == "failed" || stage == "restored" || stage == "recovery") {
        fs::remove(result, ec);
        fs::remove(job, ec);
        if (error) *error = detail.empty() ? stage : detail;
        return false;
      }
    }
    Sleep(250);
  }
  if (error) *error = "timed out waiting for idroid-installd";
  return false;
}

std::string apps_to_json(const std::string& tsv) {
  std::istringstream iss(tsv);
  std::string line;
  std::string out = "{\"apps\":[";
  bool first = true;
  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> cols;
    size_t at = 0;
    for (;;) {
      const size_t tab = line.find('\t', at);
      cols.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
      if (tab == std::string::npos) break;
      at = tab + 1;
    }
    if (cols.empty()) continue;
    if (!first) out += ",";
    first = false;
    out += "{\"bundle_id\":" + json::quote(cols[0]) +
           ",\"type\":" + json::quote(cols.size() > 1 ? cols[1] : "") +
           ",\"name\":" + json::quote(cols.size() > 2 ? cols[2] : "") +
           ",\"version\":" + json::quote(cols.size() > 3 ? cols[3] : "") +
           ",\"bundle\":" + json::quote(cols.size() > 4 ? cols[4] : "") +
           ",\"data\":" + json::quote(cols.size() > 5 ? cols[5] : "") + "}";
  }
  out += "]}";
  return out;
}

bool run_shell_command(const std::wstring& cmd, std::string* error) {
  std::wstring full = L"cmd.exe /C " + cmd;
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, full.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
    if (error) *error = "cannot run build command";
    return false;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (code != 0 && error) *error = "build command exited with code " + std::to_string(code);
  return code == 0;
}

std::string build_launch_payload(const std::string& bundle_id, bool wait_dbg,
                                 const std::vector<std::string>& launch_args,
                                 const std::vector<std::string>& env_vars) {
  std::string payload = "launch\n" + bundle_id + "\n\n" + (wait_dbg ? "1" : "0");
  for (const auto& e : env_vars) payload += "\nenv:" + e;
  for (const auto& a : launch_args) payload += "\narg:" + a;
  payload += "\n";
  return payload;
}

int cmd_install(const Places& places, const std::vector<std::wstring>& args) {
  if (args.empty()) return err_line("install requires an .ipa, .app, or .xcarchive path", 2);
  const bool want_json = has_flag(args, L"--json");
  const bool want_launch = has_flag(args, L"--launch");
  const fs::path app = args[0];
  std::error_code ec;
  if (!fs::exists(app, ec)) return err_line("path not found: " + to_utf8(app.wstring()), 2);

  const bool running = Session(places.root, 1000).runs();
  std::string bundle_id, error;
  if (!install_package(places, app, running, &bundle_id, &error)) {
    if (want_json) out_line("{\"ok\":false,\"error\":" + json::quote(error) + "}");
    return err_line(error);
  }
  std::string launched_pid;
  if (want_launch && running && !bundle_id.empty()) {
    std::string reply, lerr;
    if (run_agent_job(places, build_launch_payload(bundle_id, false, {}, {}), &reply, &lerr)) {
      while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) reply.pop_back();
      launched_pid = reply;
    } else if (!want_json) {
      err_line("installed, but launch failed: " + lerr);
    }
  }
  if (want_json) {
    out_line("{\"ok\":true,\"bundle_id\":" + json::quote(bundle_id) +
             ",\"running\":" + (running ? "true" : "false") +
             ",\"pid\":" + (launched_pid.empty() ? "null" : launched_pid) + "}");
  } else {
    out_line("installed " + (bundle_id.empty() ? to_utf8(app.filename().wstring()) : bundle_id) +
             (running ? "" : " (queued for next start)") +
             (launched_pid.empty() ? "" : " [pid " + launched_pid + "]"));
  }
  return 0;
}

int cmd_apps(const Places& places, const std::vector<std::wstring>& args) {
  const bool want_json = has_flag(args, L"--json");
  std::string reply, error;
  if (!run_agent_job(places, "listapps\n", &reply, &error)) return err_line(error);
  out_line(want_json ? apps_to_json(reply) : reply);
  return 0;
}

int cmd_launch(const Places& places, const std::vector<std::wstring>& args) {
  if (args.empty()) return err_line("launch requires a bundle ID", 2);
  const std::string bid = to_utf8(args[0]);
  const bool wait_dbg = has_flag(args, L"--wait-debugger");
  const bool terminate = has_flag(args, L"--terminate");
  const bool want_json = has_flag(args, L"--json");
  std::vector<std::string> launch_args, env_vars;
  for (size_t i = 1; i < args.size(); ++i) {
    if (args[i] == L"--env" && i + 1 < args.size()) env_vars.push_back(to_utf8(args[++i]));
    else if (args[i] == L"--args" && i + 1 < args.size()) {
      for (++i; i < args.size(); ++i) launch_args.push_back(to_utf8(args[i]));
    }
  }
  if (terminate) {
    std::string ignored, terr;
    run_agent_job(places, "terminate\n" + bid + "\n", &ignored, &terr, 5000);
    Sleep(300);
  }
  std::string reply, error;
  if (!run_agent_job(places, build_launch_payload(bid, wait_dbg, launch_args, env_vars), &reply, &error)) {
    if (want_json) out_line("{\"ok\":false,\"error\":" + json::quote(error) + "}");
    return err_line(error);
  }
  while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) reply.pop_back();
  if (want_json) out_line("{\"ok\":true,\"bundle_id\":" + json::quote(bid) + ",\"pid\":" + (reply.empty() ? "null" : reply) + "}");
  else out_line("launched " + bid + " (pid " + reply + ")");
  return 0;
}

int cmd_simple_agent(const Places& places, const std::string& op, const std::vector<std::wstring>& args) {
  if (args.empty()) return err_line(op + " requires an argument", 2);
  const bool want_json = has_flag(args, L"--json");
  const std::string target = to_utf8(args[0]);
  std::string reply, error;
  if (!run_agent_job(places, op + "\n" + target + "\n", &reply, &error)) {
    if (want_json) out_line("{\"ok\":false,\"error\":" + json::quote(error) + "}");
    return err_line(error);
  }
  while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) reply.pop_back();
  if (want_json) out_line("{\"ok\":true,\"result\":" + json::quote(reply) + "}");
  else out_line(reply);
  return 0;
}

int cmd_status(const Places& places, const std::vector<std::wstring>& args) {
  const bool want_json = has_flag(args, L"--json");
  const bool running = !places.root.empty() && Session(places.root, 500).runs();
  const builder::Toolchain tc = builder::detect_toolchain(places);
  out_line(want_json ? builder::status_json(places, tc, running) : builder::status_text(places, tc, running));
  return 0;
}

int cmd_build(const Places& places, const std::vector<std::wstring>& args) {
  builder::BuildOptions opt;
  const bool want_json = has_flag(args, L"--json");
  opt.release = has_flag(args, L"--release");
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == L"--out" && i + 1 < args.size()) opt.out_dir = args[++i];
    else if (args[i] == L"--sdk" && i + 1 < args.size()) opt.sdk = args[++i];
    else if (args[i] == L"--swiftc" && i + 1 < args.size()) opt.swiftc = args[++i];
    else if (args[i] == L"--clang" && i + 1 < args.size()) opt.clang_dir = args[++i];
    else if (args[i] == L"--remote" && i + 1 < args.size()) opt.remote_mac = to_utf8(args[++i]);
    else if (args[i] == L"--bundle-id" && i + 1 < args.size()) opt.bundle_id = to_utf8(args[++i]);
    else if (args[i] == L"--json" || args[i] == L"--release") continue;
    else if (args[i][0] != L'-' && opt.path == L".") opt.path = args[i];
  }
  const builder::BuildResult res = builder::build_project(places, opt);
  if (!res.ok) {
    if (want_json) {
      out_line("{\"ok\":false,\"error\":" + json::quote(res.error) +
               ",\"log\":" + json::quote(res.log) + "}");
    } else if (!res.log.empty()) {
      out_line(res.log);
    }
    return err_line(res.error);
  }
  if (want_json) {
    out_line("{\"ok\":true,\"name\":" + json::quote(res.name) +
             ",\"bundle_id\":" + json::quote(res.bundle_id) +
             ",\"artifact\":" + json::quote(to_utf8(res.artifact.wstring())) + "}");
  } else {
    out_line("built " + to_utf8(res.artifact.wstring()));
  }
  return 0;
}

int cmd_run(const Places& places, const std::vector<std::wstring>& args) {
  const bool watch = has_flag(args, L"--watch");
  const bool no_preview = has_flag(args, L"--no-preview");
  const bool no_open = has_flag(args, L"--no-open");
  const bool want_json = has_flag(args, L"--json");
  fs::path target = L".";
  bool target_set = false;
  std::wstring build_cmd;
  std::string bundle_id;
  uint16_t preview_port = 7070;
  builder::BuildOptions bopt;
  std::vector<std::string> launch_args, env_vars;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == L"--build-cmd" && i + 1 < args.size()) build_cmd = args[++i];
    else if (args[i] == L"--bundle-id" && i + 1 < args.size()) bundle_id = to_utf8(args[++i]);
    else if (args[i] == L"--sdk" && i + 1 < args.size()) bopt.sdk = args[++i];
    else if (args[i] == L"--swiftc" && i + 1 < args.size()) bopt.swiftc = args[++i];
    else if (args[i] == L"--clang" && i + 1 < args.size()) bopt.clang_dir = args[++i];
    else if (args[i] == L"--remote" && i + 1 < args.size()) bopt.remote_mac = to_utf8(args[++i]);
    else if (args[i] == L"--port" && i + 1 < args.size()) preview_port = static_cast<uint16_t>(_wtoi(args[++i].c_str()));
    else if (args[i] == L"--env" && i + 1 < args.size()) env_vars.push_back(to_utf8(args[++i]));
    else if (args[i] == L"--watch" || args[i] == L"--no-preview" || args[i] == L"--no-open" || args[i] == L"--json") continue;
    else if (args[i][0] != L'-' && !target_set) { target = args[i]; target_set = true; }
  }
  bopt.path = target;
  bopt.bundle_id = bundle_id;

  std::mutex state_mu;
  uint64_t reloads = 0;
  std::string last_error;
  std::string active_bundle = bundle_id;

  const auto cycle = [&](std::string* status_msg) -> bool {
    std::string error;
    fs::path artifact = target;
    std::string detected_bid = bundle_id;

    if (!build_cmd.empty()) {
      out_line("building: " + to_utf8(build_cmd));
      if (!run_shell_command(build_cmd, &error)) {
        std::lock_guard lock(state_mu);
        last_error = error;
        if (status_msg) *status_msg = error;
        err_line(error);
        return false;
      }
    } else {
      const builder::BuildResult bres = builder::build_project(places, bopt);
      if (!bres.ok) {
        std::lock_guard lock(state_mu);
        last_error = bres.error;
        if (status_msg) *status_msg = bres.error;
        if (!bres.log.empty()) out_line(bres.log);
        err_line(bres.error);
        return false;
      }
      artifact = bres.artifact;
      if (detected_bid.empty()) detected_bid = bres.bundle_id;
    }

    const bool running = Session(places.root, 1000).runs();
    if (!install_package(places, artifact, running, &detected_bid, &error)) {
      std::lock_guard lock(state_mu);
      last_error = error;
      if (status_msg) *status_msg = error;
      err_line(error);
      return false;
    }
    if (running && !detected_bid.empty()) {
      std::string reply, lerr;
      run_agent_job(places, "terminate\n" + detected_bid + "\n", &reply, &lerr, 3000);
      Sleep(250);
      if (!run_agent_job(places, build_launch_payload(detected_bid, false, launch_args, env_vars), &reply, &lerr)) {
        std::lock_guard lock(state_mu);
        last_error = "launch failed: " + lerr;
        if (status_msg) *status_msg = last_error;
        err_line(last_error);
        return false;
      }
      while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) reply.pop_back();
      {
        std::lock_guard lock(state_mu);
        active_bundle = detected_bid;
        last_error.clear();
        ++reloads;
      }
      const std::string msg = "reloaded " + detected_bid + " (pid " + reply + ")";
      if (status_msg) *status_msg = msg;
      if (want_json) out_line("{\"ok\":true,\"bundle_id\":" + json::quote(detected_bid) + ",\"pid\":" + reply + "}");
      else out_line(msg);
    } else {
      std::lock_guard lock(state_mu);
      active_bundle = detected_bid;
      last_error.clear();
      ++reloads;
      const std::string msg = "installed " + detected_bid + (running ? "" : " (queued for next start)");
      if (status_msg) *status_msg = msg;
      out_line(msg);
    }
    return true;
  };

  std::string first_msg;
  const bool first_ok = cycle(&first_msg);
  if (!watch) return first_ok ? 0 : 1;

  std::atomic<bool> stop{false};
  std::thread watch_thread([&] {
    out_line("watching " + to_utf8(target.wstring()) + " (Ctrl+C to stop)...");
    FileWatcher watcher(target);
    while (!stop.load()) {
      Sleep(350);
      if (watcher.poll_changed()) {
        Sleep(250);  // debounce multi-file writes
        watcher.reset();
        std::string msg;
        cycle(&msg);
      }
    }
  });

  if (no_preview) {
    watch_thread.join();
    return 0;
  }

  preview::Config cfg;
  cfg.root = places.root;
  cfg.log_file = places.log;
  cfg.watch_path = target;
  cfg.port = preview_port;
  cfg.bundle_id = active_bundle;
  cfg.status_json = [&] {
    const bool running = Session(places.root, 500).runs();
    std::lock_guard lock(state_mu);
    return "{\"running\":" + std::string(running ? "true" : "false") +
           ",\"bundle_id\":" + json::quote(active_bundle) +
           ",\"watch\":" + json::quote(to_utf8(target.wstring())) +
           ",\"reloads\":" + std::to_string(reloads) +
           ",\"last_error\":" + json::quote(last_error) + "}";
  };
  cfg.apps_json = [&] {
    std::string reply, err;
    if (!run_agent_job(places, "listapps\n", &reply, &err, 4000)) return std::string("{\"apps\":[]}");
    return apps_to_json(reply);
  };
  cfg.on_launch = [&](const std::string& id) {
    std::string reply, err;
    const bool ok = run_agent_job(places, build_launch_payload(id, false, launch_args, env_vars), &reply, &err, 10000);
    return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"result\":" + json::quote(ok ? reply : err) + "}";
  };
  cfg.on_terminate = [&](const std::string& id) {
    std::string reply, err;
    const bool ok = run_agent_job(places, "terminate\n" + id + "\n", &reply, &err, 5000);
    return std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
  };
  cfg.on_reload = [&](std::string* msg) { return cycle(msg); };

  const std::string url = "http://127.0.0.1:" + std::to_string(cfg.port);
  out_line("Density Live Preview running at " + url + " (Ctrl+C to stop)");
  if (!no_open) ShellExecuteW(nullptr, L"open", to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);

  std::string perr;
  const int code = preview::serve(cfg, &stop, &perr);
  stop.store(true);
  if (watch_thread.joinable()) watch_thread.join();
  return code ? err_line(perr) : 0;
}

int cmd_debug(const Places& places, const std::vector<std::wstring>& args) {
  if (args.empty()) return err_line("debug requires a bundle ID or PID", 2);
  const std::string target = to_utf8(args[0]);
  const bool want_launch = has_flag(args, L"--launch");
  const bool want_dap = has_flag(args, L"--dap");
  const bool no_lldb = has_flag(args, L"--no-lldb");
  const bool want_json = has_flag(args, L"--json");
  uint16_t port = 0;
  std::wstring symbols;
  for (size_t i = 1; i < args.size(); ++i) {
    if (args[i] == L"--port" && i + 1 < args.size()) port = static_cast<uint16_t>(_wtoi(args[++i].c_str()));
    else if (args[i] == L"--symbols" && i + 1 < args.size()) symbols = args[++i];
  }

  int pid = atoi(target.c_str());
  if (pid <= 0 || want_launch) {
    if (want_launch) {
      std::string ignored, terr;
      run_agent_job(places, "terminate\n" + target + "\n", &ignored, &terr, 3000);
      Sleep(250);
    }
    std::string reply, lerr;
    if (!run_agent_job(places, build_launch_payload(target, want_launch, {}, {}), &reply, &lerr)) {
      return err_line("cannot launch target for debugging: " + lerr);
    }
    pid = atoi(reply.c_str());
  }
  if (pid <= 0) return err_line("could not determine guest PID for " + target);

  Session session(places.root, 3000);
  if (!session.runs()) return err_line("iOS is not running");
  std::string answer;
  if (!session.ask({"debug-attach", std::to_string(pid), std::to_string(port)}, &answer)) {
    return err_line("debug-attach failed: " + answer);
  }
  const uint16_t bound = static_cast<uint16_t>(atoi(answer.c_str()));
  if (!bound) return err_line("guest did not open gdb-remote listener");

  const std::string endpoint = "connect://127.0.0.1:" + std::to_string(bound);
  if (want_json) {
    out_line("{\"ok\":true,\"pid\":" + std::to_string(pid) + ",\"endpoint\":" + json::quote(endpoint) +
             ",\"port\":" + std::to_string(bound) + "}");
    if (no_lldb) return 0;
  } else {
    out_line("gdb-remote listening at " + endpoint + " (pid " + std::to_string(pid) + ")");
  }
  if (no_lldb) return 0;

  std::wstring lldb_cmd = want_dap ? L"lldb-dap.exe" : L"lldb.exe";
  if (!want_dap) {
    lldb_cmd += L" -o \"gdb-remote 127.0.0.1:" + std::to_wstring(bound) + L"\"";
    if (!symbols.empty()) lldb_cmd += L" -o " + idw::quoted(L"target symbols add " + idw::quoted(symbols));
  }
  std::wstring full = lldb_cmd;
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, full.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
    out_line("tip: install LLVM LLDB and run: lldb -o \"gdb-remote 127.0.0.1:" + std::to_string(bound) + "\"");
    return 0;
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
}

int cmd_logs(const Places& places, const std::vector<std::wstring>& args) {
  const bool follow = has_flag(args, L"--follow");
  size_t tail_lines = 80;
  std::string filter;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == L"--tail" && i + 1 < args.size()) tail_lines = static_cast<size_t>(_wtoi(args[++i].c_str()));
    else if (args[i] == L"--filter" && i + 1 < args.size()) filter = to_utf8(args[++i]);
  }
  const auto print_tail = [&]() -> uint64_t {
    std::ifstream in(places.log, std::ios::binary);
    if (!in) return 0;
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
      if (!filter.empty() && line.find(filter) == std::string::npos) continue;
      lines.push_back(std::move(line));
    }
    const size_t start = lines.size() > tail_lines ? lines.size() - tail_lines : 0;
    for (size_t i = start; i < lines.size(); ++i) out_line(lines[i]);
    in.clear();
    in.seekg(0, std::ios::end);
    return static_cast<uint64_t>(in.tellg());
  };
  uint64_t offset = print_tail();
  if (!follow) return 0;
  for (;;) {
    Sleep(250);
    std::ifstream in(places.log, std::ios::binary);
    if (!in) continue;
    in.seekg(0, std::ios::end);
    const uint64_t sz = static_cast<uint64_t>(in.tellg());
    if (sz < offset) offset = 0;
    if (sz == offset) continue;
    in.seekg(static_cast<std::streamoff>(offset));
    std::string line;
    while (std::getline(in, line)) {
      if (!filter.empty() && line.find(filter) == std::string::npos) continue;
      out_line(line);
    }
    offset = sz;
  }
}

int cmd_crashes(const Places& places, const std::vector<std::wstring>& args) {
  const bool want_json = has_flag(args, L"--json");
  const bool latest = has_flag(args, L"--latest");
  const fs::path dir = places.root.parent_path() / L"crashes";
  std::vector<fs::path> files;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    if (e.is_regular_file(ec) && e.path().extension() == L".json") files.push_back(e.path());
  }
  std::sort(files.rbegin(), files.rend());
  if (files.empty()) {
    out_line(want_json ? "{\"crashes\":[]}" : "no crash reports recorded");
    return 0;
  }
  if (latest) {
    std::ifstream in(files[0], std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    out_line(text);
    return 0;
  }
  if (want_json) {
    std::string out = "{\"crashes\":[";
    for (size_t i = 0; i < files.size(); ++i) {
      if (i) out += ",";
      out += json::quote(to_utf8(files[i].filename().wstring()));
    }
    out += "]}";
    out_line(out);
    return 0;
  }
  for (const auto& f : files) out_line(to_utf8(f.filename().wstring()));
  return 0;
}

int cmd_preview(const Places& places, const std::vector<std::wstring>& args) {
  preview::Config cfg;
  cfg.root = places.root;
  cfg.log_file = places.log;
  bool no_open = has_flag(args, L"--no-open");
  std::wstring build_cmd;
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == L"--port" && i + 1 < args.size()) cfg.port = static_cast<uint16_t>(_wtoi(args[++i].c_str()));
    else if (args[i] == L"--build-cmd" && i + 1 < args.size()) build_cmd = args[++i];
    else if (args[i] == L"--bundle-id" && i + 1 < args.size()) cfg.bundle_id = to_utf8(args[++i]);
    else if (args[i] == L"--no-open") no_open = true;
    else if (args[i][0] != L'-' && cfg.watch_path.empty()) cfg.watch_path = args[i];
  }

  std::mutex state_mu;
  uint64_t reloads = 0;
  std::string last_error;
  std::string active_bundle = cfg.bundle_id;
  std::atomic<bool> stop{false};

  const auto do_reload = [&](std::string* msg) -> bool {
    if (cfg.watch_path.empty()) {
      if (msg) *msg = "no watch path configured";
      return false;
    }
    std::string err;
    if (!build_cmd.empty() && !run_shell_command(build_cmd, &err)) {
      std::lock_guard lock(state_mu);
      last_error = err;
      if (msg) *msg = err;
      return false;
    }
    const bool running = Session(places.root, 1000).runs();
    std::string bid = active_bundle;
    if (!install_package(places, cfg.watch_path, running, &bid, &err)) {
      std::lock_guard lock(state_mu);
      last_error = err;
      if (msg) *msg = err;
      return false;
    }
    if (running && !bid.empty()) {
      std::string reply, lerr;
      run_agent_job(places, "terminate\n" + bid + "\n", &reply, &lerr, 3000);
      Sleep(250);
      run_agent_job(places, build_launch_payload(bid, false, {}, {}), &reply, &lerr);
    }
    std::lock_guard lock(state_mu);
    active_bundle = bid;
    last_error.clear();
    ++reloads;
    if (msg) *msg = "reloaded " + bid;
    return true;
  };

  cfg.status_json = [&] {
    const bool running = Session(places.root, 500).runs();
    std::lock_guard lock(state_mu);
    return "{\"running\":" + std::string(running ? "true" : "false") +
           ",\"bundle_id\":" + json::quote(active_bundle) +
           ",\"watch\":" + json::quote(to_utf8(cfg.watch_path.wstring())) +
           ",\"reloads\":" + std::to_string(reloads) +
           ",\"last_error\":" + json::quote(last_error) + "}";
  };
  cfg.apps_json = [&] {
    std::string reply, err;
    if (!run_agent_job(places, "listapps\n", &reply, &err, 4000)) return std::string("{\"apps\":[]}");
    return apps_to_json(reply);
  };
  cfg.on_launch = [&](const std::string& id) {
    std::string reply, err;
    const bool ok = run_agent_job(places, build_launch_payload(id, false, {}, {}), &reply, &err, 10000);
    return std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"result\":" + json::quote(ok ? reply : err) + "}";
  };
  cfg.on_terminate = [&](const std::string& id) {
    std::string reply, err;
    const bool ok = run_agent_job(places, "terminate\n" + id + "\n", &reply, &err, 5000);
    return std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
  };
  cfg.on_reload = do_reload;

  std::thread watch_thread;
  if (!cfg.watch_path.empty()) {
    watch_thread = std::thread([&] {
      FileWatcher watcher(cfg.watch_path);
      while (!stop.load()) {
        Sleep(350);
        if (watcher.poll_changed()) {
          Sleep(250);
          watcher.reset();
          std::string msg;
          if (do_reload(&msg)) out_line("[preview] " + msg);
          else err_line("[preview] " + msg);
        }
      }
    });
  }

  const std::string url = "http://127.0.0.1:" + std::to_string(cfg.port);
  out_line("Density Live Preview running at " + url + " (Ctrl+C to stop)");
  if (!no_open) ShellExecuteW(nullptr, L"open", to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);

  std::string err;
  const int code = preview::serve(cfg, &stop, &err);
  stop.store(true);
  if (watch_thread.joinable()) watch_thread.join();
  return code ? err_line(err) : 0;
}

int cmd_forward(const std::vector<std::wstring>& args) {
  if (args.empty()) return err_line("forward requires LOCAL:[HOST:]REMOTE", 2);
  const std::string spec = to_utf8(args[0]);
  const size_t c1 = spec.find(':');
  if (c1 == std::string::npos) return err_line("invalid spec (expected LOCAL:REMOTE or LOCAL:HOST:REMOTE)", 2);
  const uint16_t local_port = static_cast<uint16_t>(atoi(spec.substr(0, c1).c_str()));
  std::string remote_host = "127.0.0.1";
  uint16_t remote_port = 0;
  const size_t c2 = spec.find(':', c1 + 1);
  if (c2 == std::string::npos) {
    remote_port = static_cast<uint16_t>(atoi(spec.substr(c1 + 1).c_str()));
  } else {
    remote_host = spec.substr(c1 + 1, c2 - c1 - 1);
    remote_port = static_cast<uint16_t>(atoi(spec.substr(c2 + 1).c_str()));
  }
  if (!local_port || !remote_port) return err_line("invalid port number", 2);
  out_line("forwarding 127.0.0.1:" + std::to_string(local_port) + " -> " + remote_host + ":" + std::to_string(remote_port));
  std::atomic<bool> stop{false};
  std::string err;
  return port_forward::run(local_port, remote_host, remote_port, &stop, &err) ? err_line(err) : 0;
}

}  // namespace

int cmd_new(const std::vector<std::wstring>& args) {
  if (args.empty()) return err_line("new requires an app name (e.g. density dev new MyApp)", 2);
  scaffold::Options opt;
  opt.name = to_utf8(args[0]);
  const bool want_json = has_flag(args, L"--json");
  opt.force = has_flag(args, L"--force");
  for (size_t i = 1; i < args.size(); ++i) {
    if (args[i] == L"--bundle-id" && i + 1 < args.size()) opt.bundle_id = to_utf8(args[++i]);
    else if (args[i] == L"--template" && i + 1 < args.size()) opt.tmpl = to_utf8(args[++i]);
    else if (args[i] == L"--ios" && i + 1 < args.size()) opt.min_ios = to_utf8(args[++i]);
    else if (args[i] == L"--json" || args[i] == L"--force") continue;
    else if (args[i][0] != L'-' && opt.dir.empty()) opt.dir = args[i];
  }
  const scaffold::Result res = scaffold::create_app(opt);
  if (!res.ok) {
    if (want_json) out_line("{\"ok\":false,\"error\":" + json::quote(res.error) + "}");
    return err_line(res.error);
  }
  if (want_json) {
    std::string files = "[";
    for (size_t i = 0; i < res.files.size(); ++i) {
      if (i) files += ",";
      files += json::quote(res.files[i]);
    }
    files += "]";
    out_line("{\"ok\":true,\"name\":" + json::quote(opt.name) +
             ",\"template\":" + json::quote(opt.tmpl) +
             ",\"dir\":" + json::quote(to_utf8(res.dir.wstring())) +
             ",\"files\":" + files + "}");
  } else {
    out_line("created " + opt.tmpl + " app " + opt.name + " in " + to_utf8(res.dir.wstring()));
    for (const auto& f : res.files) out_line("  " + f);
  }
  return 0;
}

int run(const Places& places, const std::vector<std::wstring>& args) {
  if (args.empty() || args[0] == L"help" || args[0] == L"--help" || args[0] == L"-h") {
    out_line(kDevUsage);
    return args.empty() ? 2 : 0;
  }
  const std::wstring& cmd = args[0];
  const std::vector<std::wstring> rest(args.begin() + 1, args.end());
  if (cmd == L"status") return cmd_status(places, rest);
  if (cmd == L"new") return cmd_new(rest);
  if (cmd == L"build") return cmd_build(places, rest);
  if (cmd == L"install") return cmd_install(places, rest);
  if (cmd == L"run") return cmd_run(places, rest);
  if (cmd == L"launch") return cmd_launch(places, rest);
  if (cmd == L"terminate") return cmd_simple_agent(places, "terminate", rest);
  if (cmd == L"uninstall") return cmd_simple_agent(places, "uninstall", rest);
  if (cmd == L"openurl") return cmd_simple_agent(places, "openurl", rest);
  if (cmd == L"apps") return cmd_apps(places, rest);
  if (cmd == L"debug") return cmd_debug(places, rest);
  if (cmd == L"logs") return cmd_logs(places, rest);
  if (cmd == L"crashes") return cmd_crashes(places, rest);
  if (cmd == L"preview") return cmd_preview(places, rest);
  if (cmd == L"forward") return cmd_forward(rest);
  if (cmd == L"sign") {
    out_line("Density signs apps ad-hoc automatically during `density dev install` using fwprep (team SIDELOADED).\n"
             "No Apple ID or iCloud account is needed to install, preview, or debug inside Density.");
    return 0;
  }
  if (cmd == L"auth") {
    out_line("Apple ID / iCloud authentication is NOT required for Density instances.\n"
             "Density executes decrypted arm64 iPhoneOS binaries with ad-hoc code signatures (like x86sim retail).\n"
             "GrandSlam/Anisette signing (via xtool auth) is only needed for deploying to a physical USB iPhone.");
    return 0;
  }
  return err_line("unknown dev command: " + to_utf8(cmd) + " (run `density dev help`)", 2);
}

}  // namespace idw::devtools::cli
