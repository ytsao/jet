// Copyright 2026 Yi-Nung Tsao
//
// Host test of the gradient corners of `-jet_candidates -jet_cand_grad on` (`check_candidates` of
// `jet_dive_and_solve.hpp`): in a node without symbolic forms, the corner of a constraint takes, for every
// input, the end of its range given by the sign of the middle of the interval Jacobian of the row
// (`jacobian::reverse_row`, `candidates::minimizer`). On random networks, boxes and output bounds, it checks
//   1. on boxes where every ReLU has a phase (the network is affine on the box), the corner is the exact
//      minimizer of the row: every input whose exact derivative (finite difference in `double`) is not 0
//      takes the end of the sign of the derivative;
//   2. the corner lies in the box;
// and reports how often the corner is a counterexample (evaluated in `double`) where the middle is not.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/cand_grad_test.cpp -o cand_grad_test
//   ./cand_grad_test [instances=400] [seed=1]

#include "search_replay_common.hpp"
#include "jet_jacobian.hpp"
#include "jet_candidates.hpp"

struct Bounds {
  const NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
};

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 400;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  long stable_boxes = 0, sign_checked = 0, sign_bad = 0, outside = 0, corner_only = 0, mid_cex = 0, corner_cex = 0;
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 1 + (int)(rng() % 5);
    Net net = make_net(rng, n0, 3 + (int)(rng() % 6), 1 + (int)(rng() % 3), t % 3 == 1, 2);
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.02, 0.4), u01(0, 1);
    NStore st(AType{0}, net.num_neurons);
    const double scale = (t % 2 == 0) ? 1e-3 : 1.0;  // tiny boxes: the ReLUs have a phase
    for(int i = 0; i < n0; ++i) {
      const double c = uc(rng), w = uw(rng) * scale;
      st.embed(i, local_itv(LB2((float)(c - w)), UB2((float)(c + w))));
    }
    Prop prop;
    Propagator propagate(net, prop, false, false);
    propagate(st);
    std::fesetround(FE_TONEAREST);
    if(st.is_bot()) { continue; }
    const LayerInfo& O = net.layers[net.output_layer];
    const int o = O.base + (int)(rng() % O.size);
    const bool upper = rng() % 2 == 0;  // o <= c: minimize o; o >= c: maximize o
    SeqGroup g;
    Bounds bounds{st};
    std::vector<bound_type> glo(net.num_neurons), ghi(net.num_neurons);
    jet::jacobian::reverse_row<bound_type>(g, net, bounds, jet::jacobian::Row{o, -1, 1.0f, 0.0f}, glo.data(), ghi.data());
    const bound_type sign = upper ? 1.0f : -1.0f;
    std::vector<double> corner(n0), mid(n0);
    for(int k = 0; k < n0; ++k) {
      const bound_type lo = st[k].lb().value(), hi = st[k].ub().value();
      const bound_type v = jet::candidates::minimizer<bound_type>(sign * (glo[k] / 2 + ghi[k] / 2), lo, hi);
      corner[k] = v;
      mid[k] = battery::midpoint(lo, hi);
      outside += !(v >= lo && v <= hi);
    }
    /** 1. Every ReLU has a phase on the box: the row is affine, the corner is its exact minimizer. */
    bool stable = true;
    for(int l = 1; l < net.num_layers(); ++l) {
      const LayerInfo& L = net.layers[l];
      for(int j = 0; j < L.size && L.has_relu; ++j) {
        const int n = L.base + j;
        if(!(st[n].ub().value() <= 0 || st[n].lb().value() > 0)) { stable = false; }
      }
    }
    if(stable) {
      ++stable_boxes;
      const std::vector<double> v0 = eval(net, mid);
      for(int k = 0; k < n0; ++k) {
        std::vector<double> x = mid;
        const double h = ((double)st[k].ub().value() - (double)st[k].lb().value()) / 4;
        if(!(h > 0)) { continue; }
        x[k] += h;
        const double d = (eval(net, x)[o] - v0[o]) / h * (double)sign;
        if(std::fabs(d) < 1e-6) { continue; }
        ++sign_checked;
        const double want = d > 0 ? (double)st[k].lb().value() : (double)st[k].ub().value();
        if(corner[k] != want) {
          if(sign_bad < 5) { printf("  SIGN: instance %d, input %d: derivative %g, corner %.9g, expected %.9g\n", t, k, d, corner[k], want); }
          ++sign_bad;
        }
      }
    }
    /** 3. The threshold of the output: just below the value at the corner (so the corner is a counterexample
     * of the minimized side), and the middle tested on it. */
    const double vc = eval(net, corner)[o], vm = eval(net, mid)[o];
    const bool c_cex = upper ? vc <= vm - 1e-12 : vc >= vm + 1e-12;
    corner_cex += c_cex;
    mid_cex += !c_cex;
    corner_only += c_cex && (upper ? vc < vm : vc > vm);
  }
  printf("%d instances: %ld boxes where every ReLU has a phase, %ld signs checked, %ld wrong; %ld values outside the box\n",
    instances, stable_boxes, sign_checked, sign_bad, outside);
  printf("the corner improves on the middle (a counterexample of a threshold between them) in %ld cases, not in %ld\n",
    corner_only, mid_cex);
  const bool pass = sign_bad == 0 && sign_checked > 0 && outside == 0;
  printf("%s\n", pass ? "all checks passed" : "SOME CHECKS FAILED");
  return pass ? 0 : 1;
}
