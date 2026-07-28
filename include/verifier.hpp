// Copyright 2026 Yi-Nung Tsao
#ifndef VERIFIER_HPP
#define VERIFIER_HPP

#include <memory>
#include <string>
#include <fstream>

#include "ibex.hpp"
#include "z3.hpp"
#include "gurobi.hpp"
#include "utility.hpp"

namespace jet {

// Common interface over the different backend solvers (Ibex, Z3, Gurobi, ...)
// so callers don't need a per-solver branch to parse, build and solve an
// instance — see make_verifier() below for the single place that still knows
// about each concrete backend.
class Verifier {
public:
  virtual ~Verifier() = default;
  virtual bool execute() = 0;
  virtual void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) = 0;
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

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) override {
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

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) override {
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

  void solve(double timeout, const std::string& instance_path, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) override {
    impl.write(instance_path.c_str());
    impl.solve(timeout, onnx_path, vnnlib_path, results_csv);
  }

  const char* file_extension() const override { return "lp"; }
};

// The single place that maps a solver_arg string to a concrete Verifier.
// Returns nullptr if solver_arg is not recognized.
inline std::unique_ptr<Verifier> make_verifier(const std::string& solver_arg, const std::string& vnnlib_path, const std::string& onnx_path) {
  if (solver_arg == "ibex-default") return std::make_unique<IbexVerifier>(vnnlib_path, onnx_path, false);
  if (solver_arg == "ibex-hc4") return std::make_unique<IbexVerifier>(vnnlib_path, onnx_path, true);
  if (solver_arg == "z3") return std::make_unique<Z3Verifier>(vnnlib_path, onnx_path);
  if (solver_arg == "gurobi") return std::make_unique<GurobiVerifier>(vnnlib_path, onnx_path);
  return nullptr;
}

} // namespace jet
#endif // VERIFIER_HPP
