// Copyright 2026 Yi-Nung Tsao
#ifndef CPU_VERIFIER_HPP
#define CPU_VERIFIER_HPP

#include <string>
#include <fstream>
#include <vector>

namespace jet {

// Implemented in src/cpu_verifier.cpp. Unlike fbarebones_verifier.cu, this is
// plain C++ — cpu_solving.hpp (a dev copy of Turbo's, see
// include/cpu_solving.hpp) has no CUDA dependency, matching how Turbo's own
// `-arch cpu` mode builds without the CUDA language enabled. Runs it
// directly on the given VNNLIB+ONNX instance.
// `extra_args` are passed through verbatim to Turbo's own `parse_args()`
// (src/config.cpp, a dev copy of Turbo's) as additional CLI flags, e.g.
// {"-seed", "42", "-disable_simplify"} — so any flag Turbo's CLI supports
// works identically here.
void run_cpu(const std::string& vnnlib_path, const std::string& onnx_path, double timeout_sec, const std::string& onnx_label, const std::string& vnnlib_label, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {});

} // namespace jet
#endif // CPU_VERIFIER_HPP
