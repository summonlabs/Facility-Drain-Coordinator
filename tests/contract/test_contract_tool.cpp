// Facility Drain Coordinator — DCCP physical fleet lifecycle.
//
// Copyright 2026 Summon Software Labs.
// Apache License 2.0. No telemetry transmission.
//
// The command line tool, as separate processes.

#include "fdc_test_support.hpp"
#include "test_harness.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace facilitydrain;
using fdc_test::TempDir;

namespace {

std::string utf8(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

struct Run {
  int code = -1;
  std::string text{};
  [[nodiscard]] bool says(std::string_view part) const { return text.find(part) != std::string::npos; }
};

/// Runs the tool with these words, UTF-8 as everywhere, and reads what it printed.
Run run_tool(const std::filesystem::path& scratch, const std::vector<std::string>& words) {
  const std::filesystem::path output = scratch / "output.txt";
  std::string line = "\"" FDC_TOOL_PATH "\"";
  for (const std::string& word : words) {
    line += " \"" + word + "\"";
  }
  Run run;
  const auto widen = [](const std::string& text) {
    std::wstring wide(static_cast<std::size_t>(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), static_cast<int>(wide.size()));
    wide.pop_back();
    return wide;
  };
  SECURITY_ATTRIBUTES inherit{};
  inherit.nLength = sizeof(inherit);
  inherit.bInheritHandle = TRUE;
  const HANDLE file = CreateFileW(output.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  FDC_REQUIRE(file != INVALID_HANDLE_VALUE);
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = file;
  startup.hStdError = file;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION process{};
  std::wstring command = widen(line);
  const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                      nullptr, &startup, &process);
  CloseHandle(file);
  FDC_REQUIRE(started != 0);
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  run.code = static_cast<int>(code);
  std::ifstream input(output, std::ios::binary);
  run.text.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
  std::erase(run.text, '\r');
  return run;
}

std::vector<std::string> creation(const std::string& root, const char* plan, const std::string& label = "rack") {
  return {"plan", "create", "--root", root, "--plan", plan, "--scope", "rack:9", "--required", "asi",
          "--scope-generation", "1", "--dependency-generation", "1", "--reservation-generation", "1",
          "--obligation-generation", "1", "--policy-generation", "1", "--topology-generation", "1",
          "--maintenance-generation", "1", "--capacity-generation", "1", "--hardware-generation", "1",
          "--firmware-generation", "1", "--policy-id", "3", "--policy-digest", digest_text("policy").to_hex(),
          "--label", label};
}

std::vector<std::string> enumeration(const std::string& root, const char* plan, const char* observed) {
  return {"enumerate", "--root", root, "--plan", plan, "--domain", "asi", "--coverage", "complete",
          "--generation", "1", "--observed", observed, "--source", "contract"};
}

}  // namespace

FDC_TEST(contract_tool, a_plan_is_created_and_enumerated) {
  TempDir dir{"contract-tool"};
  const std::string root = utf8(dir.path() / "store");
  FDC_CHECK_EQ(run_tool(dir.path(), creation(root, "11")).code, 0);
  const Run recorded = run_tool(dir.path(), enumeration(root, "11", "2"));
  FDC_CHECK_EQ(recorded.code, 0);
  FDC_CHECK(recorded.says(" accepted yes "));
}

FDC_TEST(contract_tool, a_mistyped_root_is_refused_and_not_created) {
  TempDir dir{"contract-root"};
  const std::filesystem::path missing = dir.path() / "stroe";
  const Run refused = run_tool(dir.path(), enumeration(utf8(missing), "11", "2"));
  FDC_CHECK_EQ(refused.code, 4);
  FDC_CHECK(refused.says("store-not-found"));
  FDC_CHECK(!std::filesystem::exists(missing));
}

FDC_TEST(contract_tool, the_printed_commit_is_the_one_that_was_made) {
  TempDir dir{"contract-commit"};
  const std::string root = utf8(dir.path() / "store");
  for (const char* plan : {"11", "12", "13"}) {
    FDC_CHECK_EQ(run_tool(dir.path(), creation(root, plan)).code, 0);
  }
  FDC_CHECK(run_tool(dir.path(), enumeration(root, "11", "9")).says(" commit 4\n"));
  FDC_CHECK(run_tool(dir.path(), {"store", "inspect", "--root", root}).says(" sequence 4 "));
  const Run report = run_tool(
      dir.path(), {"ingest", "--root", root, "--plan", "11", "--domain", "asi", "--state", "drained", "--generation",
                   "2", "--observed", "9", "--payload-digest", digest_text("report").to_hex(), "--residual-count", "0"});
  FDC_CHECK(report.says(" commit 5\n"));
}

FDC_TEST(contract_tool, names_of_any_script_are_kept) {
  TempDir dir{"contract-names"};
  const std::string root = utf8(dir.path() / std::filesystem::path(u8"\u5009\u5eab-\u0416"));
  FDC_CHECK_EQ(run_tool(dir.path(), creation(root, "11", "\xE5\x80\x89-\xD0\x96")).code, 0);
  const Run shown = run_tool(dir.path(), {"plan", "show", "--root", root, "--plan", "11"});
  FDC_CHECK_EQ(shown.code, 0);
  FDC_CHECK(shown.says("label=\xE5\x80\x89-\xD0\x96\n"));
}
