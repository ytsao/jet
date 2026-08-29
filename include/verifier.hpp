// Copyright 2026 Yi-Nung Tsao
#ifndef VERIFIER_HPP
#define VERIFIER_HPP

#include <memory>
#include <string>
#include <fstream>
#include <vector>
#include <iostream>

// Ibex/Z3/Gurobi are treated as optional: CMakeLists.txt only defines
// JET_WITH_IBEX/JET_WITH_Z3/JET_WITH_GUROBI when each was actually found on
// this machine (e.g. an HPC cluster typically has neither a Gurobi license
// nor Ibex installed, but is exactly where you'd want the cpu/fbarebones
// backends to work). Same detachable-dev-copy pattern as JET_WITH_CPU_SOLVER
// / JET_WITH_FBAREBONES below.
#ifdef JET_WITH_IBEX
#include "ibex.hpp"
#include "utility.hpp"
#endif
#ifdef JET_WITH_Z3
#include "z3.hpp"
#endif
#ifdef JET_WITH_GUROBI
#include "gurobi.hpp"
#endif
// SCIP is mutually exclusive with Ibex at the CMake level (see
// CMakeLists.txt): SCIP and Ibex's bundled GAOL dependency both #define
// TRUE/FALSE as bare macros, which collide when both headers land in the
// same translation unit (this file, once included from jet.cpp).
#ifdef JET_WITH_SCIP
#include "scip.hpp"
#endif
// cpu/fbarebones are NOT wrapped as Verifier subclasses — jet.cpp dispatches
// to cpu_solve()/fbarebones::fbarebones_dive_and_solve() directly, mirroring
// turbo/src/turbo.cpp's own structure (parse_args() + dispatch on
// config.arch), rather than going through this interface.

namespace jet {

inline void print_usage(const char* prog) {
  std::cerr << "Usage: " << prog << " <solver> <input.bch> [timeout_sec]\n"
            << "  solver       'hc4' or 'default'\n"
            << "  input        path to the input file (.bch or .mbx)\n"
            << "  vnnlib       path to the vnnlib file\n"
            << "  onnx         path to the onnx file\n"
            << "Example 1: " << prog << " hc4 ../benchs/solver/polynom/Brown-05.bch\n"
            << "Example 2: " << prog << " hc4 ../benchs/solver/polynom/Brown-05.vnnlib ../benchs/solver/polynom/Brown-05.onnx\n";
}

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

#ifdef JET_WITH_IBEX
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
#endif // JET_WITH_IBEX

#ifdef JET_WITH_Z3
class Z3Verifier : public Verifier {
  Z3 impl;
public:
  Z3Verifier(const std::string& vnnlib_path, const std::string& onnx_path)
    : impl(vnnlib_path, onnx_path) {}

  bool execute() override { return impl.execute(); }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    impl.write(instance_path.c_str());
    impl.solve(timeout * 1000, onnx_path, vnnlib_path, results_csv);
  }

  const char* file_extension() const override { return "smt2"; }
};
#endif // JET_WITH_Z3

#ifdef JET_WITH_GUROBI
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
#endif // JET_WITH_GUROBI

#ifdef JET_WITH_SCIP
// Exact-arithmetic backend: SCIP_SOLVER enables SCIPenableExactSolving() so
// the whole MIP encoding (LP relaxation, branch-and-bound, feasibility
// certificate) is solved over exact rationals rather than floating point —
// see the constructor in include/scip.hpp for why this is sound for a
// benchmark whose weights/bounds are ordinary doubles.
class ScipVerifier : public Verifier {
  SCIP_SOLVER impl;
public:
  ScipVerifier(const std::string& vnnlib_path, const std::string& onnx_path)
    : impl(vnnlib_path, onnx_path) {}

  bool execute() override { return impl.execute(); }

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {}) override {
    impl.write(instance_path.c_str());
    impl.solve(timeout, onnx_path, vnnlib_path, results_csv);
  }

  const char* file_extension() const override { return "cip"; }
};
#endif // JET_WITH_SCIP

// The single place that maps a solver_arg string to a concrete Verifier.
// Returns nullptr if solver_arg is not recognized.
inline std::unique_ptr<Verifier> make_verifier(const std::string& solver_arg, const std::string& vnnlib_path, const std::string& onnx_path) {
#ifdef JET_WITH_IBEX
  if (solver_arg == "ibex-default") return std::make_unique<IbexVerifier>(vnnlib_path, onnx_path, false);
  if (solver_arg == "ibex-hc4") return std::make_unique<IbexVerifier>(vnnlib_path, onnx_path, true);
#endif
#ifdef JET_WITH_Z3
  if (solver_arg == "z3") return std::make_unique<Z3Verifier>(vnnlib_path, onnx_path);
#endif
#ifdef JET_WITH_GUROBI
  if (solver_arg == "gurobi") return std::make_unique<GurobiVerifier>(vnnlib_path, onnx_path);
#endif
#ifdef JET_WITH_SCIP
  if (solver_arg == "scip") return std::make_unique<ScipVerifier>(vnnlib_path, onnx_path);
#endif
  // "cpu"/"fbarebones" are handled directly in jet.cpp, not through here.
  return nullptr;
}

// For error/usage messages — reflects which backends this build actually
// supports, rather than a hardcoded list that may not match (e.g. on a
// machine without Ibex/Gurobi installed).
inline std::string available_solvers() {
  std::vector<std::string> names;
#ifdef JET_WITH_IBEX
  names.push_back("ibex-default");
  names.push_back("ibex-hc4");
#endif
#ifdef JET_WITH_GUROBI
  names.push_back("gurobi");
#endif
#ifdef JET_WITH_Z3
  names.push_back("z3");
#endif
#ifdef JET_WITH_SCIP
  names.push_back("scip");
#endif
#ifdef JET_WITH_CPU_SOLVER
  names.push_back("cpu");
#endif
#ifdef JET_WITH_FBAREBONES
  names.push_back("fbarebones");
#endif
  std::string result;
  for (size_t i = 0; i < names.size(); ++i) {
    if (i > 0) result += ", ";
    result += names[i];
  }
  return result;
}

} // namespace jet
#endif // VERIFIER_HPP
