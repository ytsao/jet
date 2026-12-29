// Copyright 2026 Yi-Nung Tsao
//
// Host check of the parsing of `-arch jet` (`include/jet_parsing.hpp`), no GPU needed:
//   * prints the layers that `parse_network` builds from the ONNX file, and a hash of the bits of the
//     weights and the biases (to compare two versions of the parser: the same hash is the same network);
//   * with `EVAL_INPUT=<file>` (one value per input, whitespace separated), evaluates the network built
//     by `parse_network` on that point in `double` and prints its outputs, to compare with the reference
//     evaluation of the ONNX graph by `tests/onnx_reference_eval.py <model.onnx> <file>`;
//   * with `LOAD_PROPERTY=1`, loads the vnnlib file with `load_property` and prints its DNF.
//
// Usage: jet_parsing_check -arch jet -onnx_path net.onnx -vnnlib_path prop.vnnlib
// Build: as `tests/fbarebones_host_test.cu` (the host part of `src/turbo.cpp` with clang, linked with
// `src/config.cpp`, the ONNX protobuf and `tests/cuda_host_stubs.cpp`).
#include "jet_parsing.hpp"
#include <cinttypes>
#include <fstream>
#include <vector>
static uint64_t fnv(const float* p, size_t n) {
  uint64_t h = 1469598103934665603ull;
  for(size_t i = 0; i < n; ++i) { uint32_t b; std::memcpy(&b, p + i, 4); for(int k = 0; k < 4; ++k) { h ^= (b >> (8*k)) & 0xff; h *= 1099511628211ull; } }
  return h;
}
int main(int argc, char** argv) {
  auto config = parse_args(argc, argv);
  jet::Network net = jet::parse_network(config);
  printf("neurons=%d output_layer=%d layers=%d weights=%zu biases=%zu convolutions=%zu\n", net.num_neurons, net.output_layer, (int)net.layers.size(), (size_t)net.weights.size(), (size_t)net.biases.size(), (size_t)net.convs.size());
  for(int l = 0; l < (int)net.layers.size(); ++l) {
    const auto& L = net.layers[l];
    printf("  L%d kind=%d base=%d size=%d src0=%d src1=%d wb=%d bb=%d relu=%d%s\n", l, L.kind, L.base, L.size, L.src0, L.src1, L.weight_base, L.bias_base, L.has_relu, L.sigmoid ? " sigmoid=1" : "");
  }
  if(const char* xin = getenv("EVAL_INPUT")) {
    std::ifstream in(xin);
    std::vector<double> v(net.num_neurons, 0.0);
    for(int i = 0; i < net.num_inputs(); ++i) { in >> v[i]; }
    for(int l = 1; l < (int)net.layers.size(); ++l) {
      const auto& L = net.layers[l];
      for(int j = 0; j < L.size; ++j) {
        double s;
        if(L.kind == jet::LAYER_ADD) { s = v[net.layers[L.src0].base + j] + v[net.layers[L.src1].base + j]; }
        else if(L.kind == jet::LAYER_SCALE) { s = (double)net.weights[L.weight_base + j] * v[net.layers[L.src0].base + j] + (double)net.biases[L.bias_base + j]; }
        else if(L.kind == jet::LAYER_CONV) {
          const auto& S = net.layers[L.src0];
          s = net.biases[L.bias_base + j];
          const auto row = jet::conv::row_of(net, L, j);
          for(int e = 0; e < row.size(); ++e) { int c; const double w = row.term(e, c); if(w != 0.0) { s += w * v[S.base + c]; } }
        }
        else {
          const auto& S = net.layers[L.src0];
          s = net.biases[L.bias_base + j];
          for(int c = 0; c < S.size; ++c) { s += (double)net.weights[L.weight_base + c * L.size + j] * v[S.base + c]; }
        }
        v[L.base + j] = L.has_relu ? std::max(s, 0.0) : (L.sigmoid ? 1.0 / (1.0 + std::exp(-s)) : s);
      }
    }
    const auto& O = net.layers[net.output_layer];
    printf("eval:");
    for(int j = 0; j < O.size; ++j) printf(" %.9g", v[O.base + j]);
    printf("\n");
  }
  if(getenv("LOAD_PROPERTY")) {
    jet::DNF dnf;
    bool ok = jet::load_property(config, net, dnf);
    printf("property ok=%d disjuncts=%d", (int)ok, (int)dnf.size());
    if(ok && !dnf.empty()) {
      int unary = 0, binary = 0;
      for(auto& a : dnf[0]) { (a.is_binary ? binary : unary)++; }
      printf(" first: unary=%d binary=%d", unary, binary);
      if(!dnf[0].empty()) { for(auto& a : dnf[0]) if(a.is_binary) { printf(" (%d - %d <= [%g,%g])", a.x, a.y, a.k_lb, a.k_ub); break; } }
    }
    printf("\n");
  }
  printf("weights_hash=%016" PRIx64 " biases_hash=%016" PRIx64 "\n", fnv(net.weights.data(), net.weights.size()), fnv(net.biases.data(), net.biases.size()));
}
