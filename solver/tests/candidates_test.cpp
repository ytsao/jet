// Copyright 2026 Yi-Nung Tsao
//
// Host test of the candidate points of `-jet_candidates` (`include/jet_candidates.hpp`, mirrored by
// `check_candidates` of `search_replay_common.hpp`): the middle of the box and the corners chosen by the
// symbolic forms, tested as counterexamples with the strict test.
//
// On random ReLU networks (chains, with a residual layer, with a scale of the inputs), random boxes and
// counterexample regions (`Y0 <= c`, and sometimes `Y0 - Y1 <= k`), on the root and on random sub-boxes
// after the propagation of the node (the interval fixpoint and one symbolic round), it checks that
//   * every reported point is in the box and is a counterexample of the network evaluated in `double`
//     (soundness of the strict test);
//   * no point is reported on a region without counterexample (no sampled solution and the box proved
//     empty by the propagation are both consistent with it);
//   * a point just outside the region (the middle of the box above `Y0 = c` by the rounding of `c` to
//     `float`, less than an ulp) is rejected.
// It reports how many nodes with a sampled counterexample got one from the middle, and from the corners.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/candidates_test.cpp -o candidates_test
//   ./candidates_test [instances=300] [seed=1]

#include "search_replay_common.hpp"

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 gen(seed);
  long nodes = 0, nodes_with_solution = 0, found_middle = 0, found_corner = 0, found_any = 0, points_tested = 0;
  long unsound = 0, outside = 0, boundary_cases = 0, boundary_rejected = 0;
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + (int)(gen() % 5);
    Net net = make_net(gen, n0, 3 + (int)(gen() % 6), 2 + (int)(gen() % 2), (t % 3) == 1, 2 + (int)(gen() % 2));
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.05, 0.5), u01(0, 1);
    std::vector<double> lo(n0), hi(n0);
    for(int i = 0; i < n0; ++i) {
      const double c = uc(gen), w = uw(gen);
      lo[i] = (float)(c - w); hi[i] = (float)(c + w);
    }
    std::vector<std::vector<double>> samples;
    for(int s = 0; s < 3000; ++s) {
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(gen); }
      samples.push_back(eval(net, x));
    }
    const LayerInfo& O = net.layers[net.output_layer];
    const int y0 = O.base, y1 = O.base + 1;
    std::vector<double> ys;
    for(auto& v : samples) { ys.push_back(v[y0]); }
    std::sort(ys.begin(), ys.end());
    /** The region `Y0 <= c0`: at a quantile of the samples (counterexamples exist), or below them. */
    const double q = (t % 4 == 0) ? -0.05 : (t % 4 == 1 ? 0.01 : (t % 4 == 2 ? 0.2 : 0.6));
    float c0 = q < 0 ? (float)(ys.front() + q * (ys.back() - ys.front())) : (float)ys[(size_t)(q * (ys.size() - 1))];
    /** The boundary case: `c0` is the value of `Y0` at the middle of the box. */
    const bool boundary = (t % 7 == 3);
    /** Whether `Y0` at the middle is `> c0` in `double` (`c0` rounded to `float` may be above it, and
     * then the middle is a counterexample; when it is equal, the middle is a counterexample of `Y0 <= c0`
     * too, accepted when its evaluation is exact): the strict test must reject the middle. */
    bool boundary_exact = false;
    if(boundary) {
      std::vector<double> mid(n0);
      for(int i = 0; i < n0; ++i) { mid[i] = battery::midpoint((float)lo[i], (float)hi[i]); }
      const double ym = eval(net, mid)[y0];
      c0 = (float)ym;
      boundary_exact = ym > (double)c0;
    }
    Prop prop;
    if(t % 3 == 0) {
      std::vector<double> d;
      for(auto& v : samples) { d.push_back(v[y0] - v[y1]); }
      std::sort(d.begin(), d.end());
      prop.leqs.push_back(NeuronLeq{y0, y1, (float)d[d.size() / 2]});
    }
    /** The bounds are floats here, so the inner bounds are the bounds themselves. */
    NStore root(AType{0}, net.num_neurons), inner(AType{0}, net.num_neurons);
    for(int i = 0; i < n0; ++i) {
      root.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
      inner.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
    }
    root.embed(y0, local_itv(LB2::top(), UB2(c0)));
    inner.embed(y0, local_itv(LB2::top(), UB2(c0)));
    auto is_solution = [&](const std::vector<double>& v, double tol) {
      bool sol = v[y0] <= (double)c0 + tol;
      for(const NeuronLeq& c : prop.leqs) { sol = sol && v[c.x] - v[c.y] <= (double)c.k + tol; }
      return sol;
    };
    for(int bx = 0; bx < 6; ++bx) {
      std::fesetround(FE_TONEAREST);
      NStore node(root);
      std::vector<double> l(lo), h(hi);
      if(bx > 0 && !boundary) {
        for(int i = 0; i < n0; ++i) {
          const double w = (hi[i] - lo[i]) * (0.1 + 0.6 * u01(gen));
          const double a = lo[i] + (hi[i] - lo[i] - w) * u01(gen);
          l[i] = (float)a; h[i] = std::min(hi[i], (double)(float)(a + w));
          if(h[i] < l[i]) { h[i] = l[i]; }
          node.embed(i, local_itv(LB2((float)l[i]), UB2((float)h[i])));
        }
      }
      bool has_solution = false;
      for(auto& v : samples) {
        bool in = true;
        for(int i = 0; i < n0; ++i) { in = in && v[i] >= l[i] && v[i] <= h[i]; }
        has_solution = has_solution || (in && is_solution(v, -1e-7));
      }
      Propagator p(net, prop, true, false);
      p.max_rounds = 1;
      p(node);
      std::fesetround(FE_TONEAREST);
      ++nodes;
      nodes_with_solution += has_solution;
      int tested_middle = 0, tested_all = 0;
      std::vector<double> x;
      const bool middle = check_candidates(net, node, inner, prop, nullptr, tested_middle, x);
      std::vector<double> x2;
      const bool any = check_candidates(net, node, inner, prop, &p, tested_all, x2);
      std::fesetround(FE_TONEAREST);
      points_tested += tested_all;
      found_middle += middle;
      found_any += any;
      found_corner += any && !middle;
      /** The middle of the node is the middle of the box when the propagation kept the inputs. */
      bool inputs_kept = !node.is_bot();
      for(int i = 0; inputs_kept && i < n0; ++i) {
        inputs_kept = node[i].lb().value() == (float)lo[i] && node[i].ub().value() == (float)hi[i];
      }
      if(boundary && bx == 0 && boundary_exact && inputs_kept) {
        ++boundary_cases;
        boundary_rejected += !middle;
        if(middle) { ++unsound; printf("  BOUNDARY MIDDLE ACCEPTED: instance %d\n", t); }
      }
      for(const std::vector<double>* pt : {&x, &x2}) {
        if(pt->empty()) { continue; }
        for(int i = 0; i < n0; ++i) {
          if((*pt)[i] < l[i] || (*pt)[i] > h[i]) { ++outside; break; }
        }
        const auto v = eval(net, *pt);
        if(!is_solution(v, 0.0)) {
          if(unsound < 5) { printf("  NOT A COUNTEREXAMPLE: instance %d box %d, Y0 = %.9g > c0 = %.9g\n", t, bx, v[y0], (double)c0); }
          ++unsound;
        }
      }
      if((middle || any) && node.is_bot()) { ++unsound; printf("  REPORTED ON AN EMPTY NODE: instance %d box %d\n", t, bx); }
    }
  }
  printf("instances: %d, nodes: %ld (%ld with a sampled counterexample), points tested: %ld\n", instances, nodes, nodes_with_solution, points_tested);
  printf("counterexamples found: middle %ld, corners only %ld, total %ld\n", found_middle, found_corner, found_any);
  printf("boundary cases (middle above Y0 = c by less than an ulp, inputs kept by the propagation): %ld, rejected by the strict test: %ld\n", boundary_cases, boundary_rejected);
  printf("reported points outside the box: %ld, not counterexamples: %ld\n", outside, unsound);
  return (unsound != 0 || outside != 0) ? 1 : 0;
}
