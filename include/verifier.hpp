// Copyright 2026 Yi-Nung Tsao
#ifndef VERIFIER_HPP
#define VERIFIER_HPP

#include <memory>
#include <string>
#include <fstream>
#include <vector>

#include "ibex.hpp"
#include "z3.hpp"
#include "gurobi.hpp"
#include "utility.hpp"
#ifdef JET_WITH_FBAREBONES
#include "fbarebones_verifier.hpp"
#endif
#ifdef JET_WITH_CPU_SOLVER
#include "cpu_verifier.hpp"
#endif

namespace jet {

// Common interface over the different backend solvers (Ibex, Z3, Gurobi, ...)
// so callers don't need a per-solver branch to parse, build and solve an
// instance — see make_verifier() below for the single place that still knows
// about each concrete backend.
class Verifier {
public:
  virtual ~Verifier() = default;
  virtual bool execute() = 0;
  // extra_args: additional CLI flags forwarded verbatim to backends that
  // support them (currently cpu/fbarebones, via Turbo's own parse_args() —
  // see config.cpp). Backends that don't support extra config (Ibex/Z3/
  // Gurobi) just ignore it.
  virtual void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) = 0;
  // Extension of the intermediate instance file each backend writes out (e.g. for debugging/reuse).
  virtual const char* file_extension() const = 0;
};

class IbexVerifier : public Verifier {
  IBEX impl;
  bool use_hc4;
public:
  IbexVerifier(const std::string& vnnlib_path, const std::string& onnx_path, bool use_hc4)
    : impl(vnnlib_path, onnx_path), use_hc4(use_hc4) {}

  bool execute() override { return impl.execute(); }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    fly(impl, timeout, use_hc4, instance_path.c_str(), onnx_path, vnnlib_path, results_csv);
  }

  const char* file_extension() const override { return "bch"; }
};

class Z3Verifier : public Verifier {
  Z3 impl;
public:
  Z3Verifier(const std::string& vnnlib_path, const std::string& onnx_path)
    : impl(vnnlib_path, onnx_path) {}

  bool execute() override { return impl.execute(); }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    fly(impl, timeout * 1000, instance_path.c_str(), onnx_path, vnnlib_path, results_csv);
  }

  const char* file_extension() const override { return "smt2"; }
};

class GurobiVerifier : public Verifier {
  GUROBI impl;
public:
  GurobiVerifier(const std::string& vnnlib_path, const std::string& onnx_path)
    : impl(vnnlib_path, onnx_path) {}

  bool execute() override { return impl.execute(); }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    impl.write(instance_path.c_str());
    impl.solve(timeout, onnx_path, vnnlib_path, results_csv);
  }

  const char* file_extension() const override { return "lp"; }
};

#ifdef JET_WITH_FBAREBONES
// fbarebones (include/fbarebones_dive_and_solve.hpp) parses and solves
// in a single GPU call, unlike the other backends. execute() is a no-op —
// there's no separate host-side parse step to expose — and file_extension()
// returns "" since it reads the vnnlib/onnx paths directly rather than
// through an intermediate instance file.
class FbarebonesVerifier : public Verifier {
  std::string vnnlib_path, onnx_path, onnx_label, vnnlib_label;
public:
  FbarebonesVerifier(const std::string& vnnlib_path, const std::string& onnx_path)
    : vnnlib_path(vnnlib_path), onnx_path(onnx_path) {}

  bool execute() override { return true; }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path_label, const std::string& vnnlib_path_label, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    run_fbarebones(vnnlib_path, onnx_path, timeout, onnx_path_label, vnnlib_path_label, results_csv, extra_args);
  }

  const char* file_extension() const override { return ""; }
};
#endif // JET_WITH_FBAREBONES

#ifdef JET_WITH_CPU_SOLVER
// cpu (include/cpu_solving.hpp) mirrors FbarebonesVerifier's shape — a
// single call does both parsing and solving, no intermediate instance file.
class CpuVerifier : public Verifier {
  std::string vnnlib_path, onnx_path;
public:
  CpuVerifier(const std::string& vnnlib_path, const std::string& onnx_path)
    : vnnlib_path(vnnlib_path), onnx_path(onnx_path) {}

  bool execute() override { return true; }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path_label, const std::string& vnnlib_path_label, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    run_cpu(vnnlib_path, onnx_path, timeout, onnx_path_label, vnnlib_path_label, results_csv, extra_args);
  }

  const char* file_extension() const override { return ""; }
};
#endif // JET_WITH_CPU_SOLVER

// The single place that maps a solver_arg string to a concrete Verifier.
// Returns nullptr if solver_arg is not recognized.
inline std::unique_ptr<Verifier> make_verifier(const std::string& solver_arg, const std::string& vnnlib_path, const std::string& onnx_path) {
  if (solver_arg == "ibex-default") return std::make_unique<IbexVerifier>(vnnlib_path, onnx_path, false);
  if (solver_arg == "ibex-hc4") return std::make_unique<IbexVerifier>(vnnlib_path, onnx_path, true);
  if (solver_arg == "z3") return std::make_unique<Z3Verifier>(vnnlib_path, onnx_path);
  if (solver_arg == "gurobi") return std::make_unique<GurobiVerifier>(vnnlib_path, onnx_path);
#ifdef JET_WITH_FBAREBONES
  if (solver_arg == "fbarebones") return std::make_unique<FbarebonesVerifier>(vnnlib_path, onnx_path);
#endif
#ifdef JET_WITH_CPU_SOLVER
  if (solver_arg == "cpu") return std::make_unique<CpuVerifier>(vnnlib_path, onnx_path);
#endif
  return nullptr;
}

} // namespace jet
#endif // VERIFIER_HPP
