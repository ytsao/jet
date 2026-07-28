// Copyright 2026 Yi-Nung Tsao

// Plain C++ (no CUDA needed) — matches how Turbo's own `-arch cpu` mode
// builds without the CUDA language enabled.

#include "cpu_verifier.hpp"
#include "config.hpp"
#include "cpu_solving.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <unistd.h>

namespace {

// cpu_solve() (like fbarebones_dive_and_solve()) calls exit(EXIT_FAILURE)
// directly on several error paths inside common_solving.hpp (e.g. a failed
// interpret() prints diagnostics via diagnostics2.print() and then exits) --
// bypassing any ordinary return path. Redirecting stdout to a temp file to
// recover the sat/unsat verdict (see below) would otherwise silently eat
// those diagnostics: exit() runs before we get a chance to restore/echo the
// captured file. Register an atexit handler to guarantee that still happens.
int g_tmp_fd = -1;
int g_saved_stdout = -1;
char g_tmpl[] = "/tmp/jet_cpu_XXXXXX";

void restore_and_dump_stdout() {
  if (g_saved_stdout < 0) return;
  fflush(stdout);
  dup2(g_saved_stdout, fileno(stdout));
  close(g_saved_stdout);
  g_saved_stdout = -1;

  lseek(g_tmp_fd, 0, SEEK_SET);
  FILE* f = fdopen(g_tmp_fd, "r");
  if (f) {
    char line[256];
    while (fgets(line, sizeof(line), f)) {
      std::cout << line;
    }
    fclose(f);
  } else {
    close(g_tmp_fd);
  }
  std::remove(g_tmpl);
}

} // namespace

namespace jet {

void run_cpu(const std::string& vnnlib_path, const std::string& onnx_path, double timeout_sec, const std::string& onnx_label, const std::string& vnnlib_label, std::ofstream& results_csv, const std::vector<std::string>& extra_args) {
  using namespace battery;

  // Build a synthetic argv and reuse Turbo's own CLI parser (parse_args(),
  // src/config.cpp) rather than setting Configuration fields by hand -- this
  // way every flag Turbo's CLI supports (-seed, -disable_simplify, -fp,
  // -eps_var_order, ...) works here too, via extra_args.
  std::vector<std::string> argv_storage = {
    "jet", "-arch", "cpu",
    "-vnnlib_path", vnnlib_path,
    "-onnx_path", onnx_path,
    "-t", std::to_string(static_cast<size_t>(timeout_sec * 1000.0)),
  };
  argv_storage.insert(argv_storage.end(), extra_args.begin(), extra_args.end());
  std::vector<char*> argv_ptrs;
  argv_ptrs.reserve(argv_storage.size());
  for (auto& s : argv_storage) {
    argv_ptrs.push_back(s.data());
  }
  Configuration<standard_allocator> config = parse_args(static_cast<int>(argv_ptrs.size()), argv_ptrs.data());

  // cpu_solve() reports its verdict ("sat"/"unsat"/"unknown"/"timeout") only
  // via printf and returns void -- capture stdout so we can still log a
  // result to the CSV in the format the other backends use. See
  // restore_and_dump_stdout() above for why an atexit handler is needed
  // rather than a plain post-call restore.
  g_tmp_fd = mkstemp(g_tmpl);
  fflush(stdout);
  g_saved_stdout = dup(fileno(stdout));
  dup2(g_tmp_fd, fileno(stdout));
  std::atexit(restore_and_dump_stdout);

  auto start = std::chrono::steady_clock::now();
  cpu_solve(config);
  auto end = std::chrono::steady_clock::now();
  double elapsed = std::chrono::duration<double>(end - start).count();

  // Normal return path: recover the verdict ourselves (the atexit handler
  // only restores/echoes stdout, it doesn't parse it), then restore/echo now
  // rather than waiting for process exit, so the CSV row below is accurate.
  fflush(stdout);
  lseek(g_tmp_fd, 0, SEEK_SET);
  std::string result = "unknown";
  FILE* f = fdopen(dup(g_tmp_fd), "r");
  if (f) {
    char line[256];
    while (fgets(line, sizeof(line), f)) {
      std::string s(line);
      while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
      if (s == "sat" || s == "unsat" || s == "unknown" || s == "timeout") {
        result = s;
      }
    }
    fclose(f);
  }
  restore_and_dump_stdout();

  results_csv << onnx_label << "," << vnnlib_label << "," << result << "," << elapsed << std::endl;
}

} // namespace jet
