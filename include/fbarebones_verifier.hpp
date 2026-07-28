// Copyright 2026 Yi-Nung Tsao
#ifndef FBAREBONES_VERIFIER_HPP
#define FBAREBONES_VERIFIER_HPP

#include <string>
#include <fstream>
#include <vector>

namespace jet {

// Implemented in src/fbarebones_verifier.cu (compiled as CUDA) so that the
// rest of jet (this header, verifier.hpp, jet.cpp) can stay plain C++ and
// still be built on machines without nvcc/CUDA — only this one translation
// unit needs the GPU toolchain. It runs the fbarebones GPU solver
// (include/fbarebones_dive_and_solve.hpp — a dev copy of Turbo's, kept here
// so it can be iterated on separately from turbo/ until ready to port back)
// directly on the given VNNLIB+ONNX instance, using the same `-arch
// fbarebones` semantics Turbo's own CLI exposes.
// `extra_args` are passed through verbatim to Turbo's own `parse_args()`
// (src/config.cpp, a dev copy of Turbo's) as additional CLI flags.
void run_fbarebones(const std::string& vnnlib_path, const std::string& onnx_path, double timeout_sec, const std::string& onnx_label, const std::string& vnnlib_label, std::ofstream& results_csv, const std::vector<std::string>& extra_args = {});

} // namespace jet
#endif // FBAREBONES_VERIFIER_HPP
