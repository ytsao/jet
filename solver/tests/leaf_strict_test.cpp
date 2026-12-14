// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-jet_leaf_check` (`propagate` of `jet_dive_and_solve.hpp`): a leaf of the search is a
// node whose inputs are points and whose propagation is not empty.
//   * lenient: the leaf is reported as a counterexample;
//   * strict (default): its point is reported only if it passes the strict test (`check_candidates`
//     of `search_replay_common.hpp`, the mirror of the kernel, without the corners); otherwise the
//     leaf is unknown.
// On random networks (ReLU, and sigmoid), random points and counterexample regions `Y0 <= c` with
// `c` at a small distance (both signs) of the value of `Y0` at the point, and an inner box (the vnnlib
// bounds rounded inward) that sometimes excludes the point by one ulp, it counts the leaves reported by
// each rule that are not counterexamples of the real-valued network (evaluated in `long double`, with
// the point in the inner box). The test fails if the strict rule reports one.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/leaf_strict_test.cpp -o leaf_strict_test
//   ./leaf_strict_test [instances=300] [seed=1]

#include "search_replay_common.hpp"

using LD = long double;

static LD sig_ref(LD z) { return z >= 0 ? 1.0L / (1.0L + expl(-z)) : expl(z) / (1.0L + expl(z)); }
static std::vector<LD> eval_ld(const Net& net, const std::vector<double>& x) {
  std::vector<LD> v(net.num_neurons, 0.0L);
  for(int i = 0; i < net.num_inputs(); ++i) { v[i] = x[i]; }
  for(int l = 1; l < net.num_layers(); ++l) {
    const LayerInfo& L = net.layers[l];
    for(int j = 0; j < L.size; ++j) {
      LD s;
      if(L.kind == jet::symbolic::KIND_ADD) { s = v[net.layers[L.src0].base + j] + v[net.layers[L.src1].base + j]; }
      else {
        const LayerInfo& S = net.layers[L.src0];
        s = net.biases[L.bias_base + j];
        for(int c = 0; c < S.size; ++c) { s += (LD)net.weights[L.weight_base + c * L.size + j] * v[S.base + c]; }
      }
      v[L.base + j] = L.has_relu ? (s > 0 ? s : 0.0L) : (L.sigmoid ? sig_ref(s) : s);
    }
  }
  return v;
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 gen(seed);
  std::uniform_real_distribution<double> u01(0, 1);
  long leaves = 0, lenient_reported = 0, lenient_false = 0, strict_reported = 0, strict_false = 0, strict_unknown_true = 0;
  long outside_inner = 0, lenient_outside = 0;
  const double deltas[] = {-0.3, -1e-2, -1e-4, -1e-6, -1e-7, 0.0, 1e-7, 1e-6, 1e-4, 1e-2, 0.3};
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + gen() % 5;
    Net net = make_net(gen, n0, 4 + gen() % 8, 2 + gen() % 3, (t % 3) == 1, 2);
    const bool sig = (t % 2) == 1;
    if(sig) { for(auto& L : net.layers) { if(L.has_relu) { L.has_relu = 0; L.sigmoid = 1; } } }
    /** Large weights make the intervals of a point wide (as on the cora models). */
    const float scale = (t % 4 == 3) ? 3.0f : 1.0f;
    for(float& w : net.weights) { w *= scale; }
    const int y0 = net.layers[net.output_layer].base;
    for(int s = 0; s < 40; ++s) {
      std::fesetround(FE_TONEAREST);
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = (float)((u01(gen) - 0.5) * 2); }
      const auto v = eval_ld(net, x);
      for(double d : deltas) {
        std::fesetround(FE_TONEAREST);
        const float c = (float)((double)v[y0] + d * (1.0 + std::fabs((double)v[y0])));
        /** The inner box: the point itself, or (one leaf in five) excluding it by one ulp on one side. */
        NStore inner(AType{0}, net.num_neurons);
        const bool exclude = (gen() % 5) == 0;
        for(int i = 0; i < n0; ++i) {
          float lo = (float)x[i], hi = (float)x[i];
          if(exclude && i == 0) { lo = std::nextafter(lo, 1e30f); hi = std::nextafter(hi, 1e30f); }
          inner.embed(i, local_itv(LB2(lo), UB2(hi)));
        }
        inner.embed(y0, local_itv(LB2::top(), UB2(c)));
        Prop prop;
        NStore node(AType{0}, net.num_neurons);
        for(int i = 0; i < n0; ++i) { node.embed(i, local_itv(LB2((float)x[i]), UB2((float)x[i]))); }
        node.embed(y0, local_itv(LB2::top(), UB2(c)));
        Propagator p(net, prop, false, false);
        p(node);
        std::fesetround(FE_TONEAREST);
        ++leaves;
        const bool truth = v[y0] <= (LD)c && !exclude;
        outside_inner += exclude;
        /** lenient: the propagation is not empty. */
        const bool lenient = !node.is_bot();
        lenient_reported += lenient;
        lenient_false += lenient && !truth;
        lenient_outside += lenient && exclude;
        /** strict: the leaf's point passes the strict test. */
        int tested = 0; std::vector<double> pt;
        const bool strict = lenient && check_candidates(net, node, inner, prop, nullptr, tested, pt);
        std::fesetround(FE_TONEAREST);
        strict_reported += strict;
        if(strict && !truth) {
          if(strict_false < 5) { printf("  STRICT FALSE COUNTEREXAMPLE: instance %d, Y0 = %.12Lg, c = %.12g\n", t, v[y0], (double)c); }
          ++strict_false;
        }
        strict_unknown_true += lenient && !strict && truth;
      }
    }
  }
  printf("leaves: %ld (%ld with the point outside the inner box)\n", leaves, outside_inner);
  printf("lenient: %ld reported, %ld not counterexamples (%ld of them outside the inner box)\n", lenient_reported, lenient_false, lenient_outside);
  printf("strict:  %ld reported, %ld not counterexamples; %ld true counterexamples left unknown\n", strict_reported, strict_false, strict_unknown_true);
  return strict_false == 0 ? 0 : 1;
}
