// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-under scip` (`include/jet_scip.hpp`): the MIP of a node solved by SCIP in exact mode,
// the strict test of its point, and the parallel workers (`Manager`).
//
// On random networks (affine layers with ReLU, residual additions, elementwise scale layers), random
// input boxes and random properties (bounds of the outputs and comparisons, with thresholds taken from
// the sampled outputs so that both answers occur), with the node given by an outward interval evaluation
// of a random sub-box of the input box, it checks that
//   A. (soundness) every point of a `found` node satisfies the property, evaluated again in `double`
//      independently of `jet_scip.hpp`, and lies in the node;
//   B. (exact answers) no `none` node has a sampled point of margin at least `-scip_margin` + 1e-7;
//   C. (completeness on robust nodes) a node with a sampled point of margin at least 1e-3 is `found`;
//   D. `count_unstable` counts the ReLUs of unknown phase;
//   F. the strict test (`strict_check`) rejects a found point once one constraint of the region is moved
//      just past it, and accepts it when they are all relaxed;
//   G. a node with ReLU splits at `jet_split_point()` and huge or infinite hidden bounds is answered
//      without error, and its point is a counterexample;
//   P. the proof mode (`Options::prove`, `-scip_mode race`), over the region rounded outward (a little
//      larger): a `closed` node has no sampled point of margin >= 0 and is not `found` in the search mode;
//      a robust node is not `closed`; the split nodes of G are answered without error, and a `closed` one
//      is not `found` in the search mode;
//   X. the exact counterexamples (`Options::exact_cex`, `-scip_cex exact`): the rational point of a `found`
//      node, evaluated exactly (GMP rationals, the weights being floats), lies in the node and in the inner
//      region and satisfies the property (margin >= 0, exactly), in the search and the proof modes (a node
//      of the proof mode whose MIP relaxed a ReLU gives a float point checked by the strict test); in the
//      search mode, a node `found` or `uncertified` with the floats is `found` exactly;
//   Q. the bounds of the pre-activations from the GPU (`-scip_pre gpu`): the backward contractor (all the rows)
//      runs on the node within the region rounded outward, as in the kernel, and its bounds `p_lb`, `p_ub` of
//      the ReLUs are given to SCIP with the bounds of the propagated node: every sampled point of that region
//      has its pre-activations within them; in the search, proof and exact modes, the answers with and without
//      them agree (a solution in both or in neither when both are decided), never more binaries with them, a
//      point found with them is a counterexample (exactly, in the exact mode), and a node closed with them
//      has no sampled point of margin >= 0, and the big-M coefficients are never looser with them; the
//      binaries saved and the big-M coefficients (`sum -l` over the unstable ReLUs) are reported;
//   T. the time breakdown of every node of A, P and G (`Result::setup_seconds`, `build_seconds`,
//      `solve_seconds`, `teardown_seconds`): no part is negative, they add up to at most `seconds`, a node
//      solved by SCIP has a positive setup and solve, and the means are reported;
//   E. the `Manager` with 1 and 4 worker processes (this executable, `worker_main`), given the nodes of
//      an instance, finds a counterexample exactly when one of them is `found` alone, and its point passes
//      the strict test;
// and reports the answers.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS, and SCIP 10 built
// with exact solving installed in $SCIP):
//   clang++ -std=c++20 -O2 -frounding-math -pthread -DJET_WITH_SCIP -DCUDA_THREADS_PER_BLOCK=256
//     -Iinclude -Itests -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include
//     -I../lala-power/include -I$SCIP/include tests/scip_under_test.cpp -o scip_under_test
//     -L$SCIP/lib -lscip -lgmp -Wl,-rpath,$SCIP/lib
//   ./scip_under_test [instances=60] [seed=1]

#include <gmpxx.h>
#include <sstream>
#include "search_replay_common.hpp"
#include "jet_scip.hpp"

using namespace jet::scip_under;

static Net random_net(std::mt19937& rng) {
  std::uniform_int_distribution<int> n0d(2, 5), wd(3, 8), dd(1, 3), od(2, 3);
  Net net;
  auto add = [&](int kind, int size, int src0, int src1, bool relu) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
    std::normal_distribution<double> nb(0.0, 0.2);
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      std::normal_distribution<double> nw(0.0, std::sqrt(2.0 / fin));
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back((float)nw(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    else if(kind == jet::symbolic::KIND_SCALE) {
      std::uniform_real_distribution<double> sd(0.5, 2.0);
      for(int j = 0; j < size; ++j) { net.weights.push_back((float)(sd(rng) * (rng() % 2 ? 1 : -1))); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  const int n0 = n0d(rng), w = wd(rng), depth = dd(rng);
  int prev = add(jet::symbolic::KIND_INPUT, n0, -1, -1, false);
  if(rng() % 3 == 0) { prev = add(jet::symbolic::KIND_SCALE, n0, prev, -1, false); }
  prev = add(jet::symbolic::KIND_AFFINE, w, prev, -1, true);
  const int skip = prev;
  for(int d = 1; d < depth; ++d) {
    prev = add(jet::symbolic::KIND_AFFINE, w, prev, -1, true);
    if(d == 1 && rng() % 2 == 0) { prev = add(jet::symbolic::KIND_ADD, w, prev, skip, rng() % 2 == 0); }
  }
  net.output_layer = add(jet::symbolic::KIND_AFFINE, od(rng), prev, -1, false);
  return net;
}

/** The margin of the property at the point of values `v` (independent of `jet_scip.hpp`). */
static double margin_of(const Region& r, int n0, const std::vector<double>& v) {
  double m = std::numeric_limits<double>::infinity();
  for(int i = n0; i < (int)v.size(); ++i) {
    if(std::isfinite(r.lb[i])) { m = std::min(m, v[i] - r.lb[i]); }
    if(std::isfinite(r.ub[i])) { m = std::min(m, r.ub[i] - v[i]); }
  }
  for(const Leq& q : r.leqs) { m = std::min(m, q.k - (v[q.x] - v[q.y])); }
  return m;
}

struct Instance {
  Net net;
  Region region;
  std::vector<float> lb, ub;  // the node
  double best_sampled = -std::numeric_limits<double>::infinity();
};

static Instance make_instance(std::mt19937& rng) {
  Instance I;
  I.net = random_net(rng);
  const Net& net = I.net;
  const int N = net.num_neurons, n0 = net.num_inputs();
  const int ob = net.layers[net.output_layer].base, no = net.layers[net.output_layer].size;
  std::uniform_real_distribution<double> u01(0.0, 1.0);
  // The input box (floats) and a sub-box: the node.
  std::vector<double> blo(n0), bhi(n0), nlo(n0), nhi(n0);
  for(int k = 0; k < n0; ++k) {
    const double c = u01(rng) * 2 - 1, h = 0.05 + u01(rng);
    blo[k] = (float)(c - h); bhi[k] = (float)(c + h);
    const double a = blo[k] + u01(rng) * (bhi[k] - blo[k]) * 0.5, b = bhi[k] - u01(rng) * (bhi[k] - blo[k]) * 0.5;
    nlo[k] = (float)std::min(a, b); nhi[k] = (float)std::max(a, b);
  }
  // Samples of the node, for the thresholds of the property.
  std::vector<std::vector<double>> samples;
  for(int t = 0; t < 400; ++t) {
    std::vector<double> x(n0);
    for(int k = 0; k < n0; ++k) { x[k] = nlo[k] + u01(rng) * (nhi[k] - nlo[k]); }
    samples.push_back(eval(net, x));
  }
  I.region.lb.assign(N, -std::numeric_limits<double>::infinity());
  I.region.ub.assign(N, std::numeric_limits<double>::infinity());
  for(int k = 0; k < n0; ++k) { I.region.lb[k] = blo[k]; I.region.ub[k] = bhi[k]; }
  // The property: a bound of one output at a quantile, or a comparison of two outputs with a shift.
  const double q = u01(rng) < 0.5 ? 0.97 : 0.995;  // only a few samples satisfy it
  const int o = ob + (int)(rng() % no);
  std::vector<double> vals;
  for(auto& s : samples) { vals.push_back(s[o]); }
  std::sort(vals.begin(), vals.end());
  const int kind = (int)(rng() % 3);
  if(kind == 0) { I.region.lb[o] = (float)vals[(size_t)(q * (vals.size() - 1))]; }
  else if(kind == 1) { I.region.ub[o] = (float)vals[(size_t)((1 - q) * (vals.size() - 1))]; }
  else {
    const int o2 = ob + (int)((o - ob + 1) % no);
    std::vector<double> d;
    for(auto& s : samples) { d.push_back(s[o] - s[o2]); }
    std::sort(d.begin(), d.end());
    I.region.leqs.push_back(Leq{o, o2, (double)(float)d[(size_t)((1 - q) * (d.size() - 1))]});
  }
  if(u01(rng) < 0.3) {  // sometimes a second, unsatisfiable-looking constraint
    const int o3 = ob + (int)(rng() % no);
    std::vector<double> v3;
    for(auto& s : samples) { v3.push_back(s[o3]); }
    std::sort(v3.begin(), v3.end());
    I.region.lb[o3] = std::max(I.region.lb[o3], (double)(float)v3[v3.size() / 2]);
  }
  // The node: outward interval evaluation of the sub-box, in floats.
  std::vector<double> lo(N), hi(N);
  for(int k = 0; k < n0; ++k) { lo[k] = nlo[k]; hi[k] = nhi[k]; }
  SeqGroup g;
  jet::candidates::evaluate(g, net, lo.data(), hi.data());
  I.lb.resize(N); I.ub.resize(N);
  for(int i = 0; i < N; ++i) { I.lb[i] = battery::rd_cast<float>(lo[i]); I.ub[i] = battery::ru_cast<float>(hi[i]); }
  // The best sampled margin in the node and the region.
  for(int t = 0; t < 4000; ++t) {
    std::vector<double> x(n0);
    for(int k = 0; k < n0; ++k) { x[k] = std::max(nlo[k], blo[k]) + u01(rng) * (std::min(nhi[k], bhi[k]) - std::max(nlo[k], blo[k])); }
    I.best_sampled = std::max(I.best_sampled, margin_of(I.region, n0, eval(net, x)));
  }
  return I;
}

/** The network evaluated exactly on the rational point `x` (the weights and biases are floats, so
 * rationals). */
static std::vector<mpq_class> eval_exact(const Net& net, const std::vector<mpq_class>& x) {
  std::vector<mpq_class> v(net.num_neurons);
  for(int i = 0; i < net.num_inputs(); ++i) { v[i] = x[i]; }
  for(int l = 1; l < net.num_layers(); ++l) {
    const LayerInfo& L = net.layers[l];
    for(int j = 0; j < L.size; ++j) {
      mpq_class s;
      if(L.kind == jet::symbolic::KIND_ADD) { s = v[net.layers[L.src0].base + j] + v[net.layers[L.src1].base + j]; }
      else if(L.kind == jet::symbolic::KIND_SCALE) {
        s = mpq_class((double)net.weights[L.weight_base + j]) * v[net.layers[L.src0].base + j] + mpq_class((double)net.biases[L.bias_base + j]);
      }
      else if(L.kind == jet::symbolic::KIND_CONV) {
        const LayerInfo& S = net.layers[L.src0];
        s = mpq_class((double)net.biases[L.bias_base + j]);
        const auto row = jet::conv::row_of(net, L, j);
        for(int e = 0; e < row.size(); ++e) { int c; const double w = row.term(e, c); if(w != 0.0) { s += mpq_class(w) * v[S.base + c]; } }
      }
      else {
        const LayerInfo& S = net.layers[L.src0];
        s = mpq_class((double)net.biases[L.bias_base + j]);
        for(int c = 0; c < S.size; ++c) { s += mpq_class((double)net.weights[L.weight_base + c * L.size + j]) * v[S.base + c]; }
      }
      v[L.base + j] = (L.has_relu && s < 0) ? mpq_class(0) : s;
    }
  }
  return v;
}

/** Whether the exact point of `r` (`Result::exact`) is a counterexample in the node and the inner region. */
static bool exact_ok(const Net& net, const Region& region, const float* nlb, const float* nub, const Result& r) {
  const int n0 = net.num_inputs();
  std::vector<mpq_class> x;
  std::istringstream in(r.exact);
  std::string line;
  while(std::getline(in, line)) { mpq_class q(line); q.canonicalize(); x.push_back(q); }
  if((int)x.size() != n0) { if(getenv("XDBG")) printf("  xdbg: %zu values for %d inputs: [%s]\n", x.size(), n0, r.exact.c_str()); return false; }
  for(int k = 0; k < n0; ++k) {
    if(x[k] < mpq_class((double)nlb[k]) || x[k] > mpq_class((double)nub[k])) { if(getenv("XDBG")) printf("  xdbg: input %d out of the node\n", k); return false; }
  }
  const std::vector<mpq_class> v = eval_exact(net, x);
  for(int i = 0; i < net.num_neurons; ++i) {
    if(std::isfinite(region.lb[i]) && v[i] < mpq_class(region.lb[i])) { if(getenv("XDBG")) printf("  xdbg: neuron %d below %g by %g (r.lo %g)\n", i, region.lb[i], mpq_class(mpq_class(region.lb[i]) - v[i]).get_d(), r.lo[i]); return false; }
    if(std::isfinite(region.ub[i]) && v[i] > mpq_class(region.ub[i])) { if(getenv("XDBG")) printf("  xdbg: neuron %d above %g by %g (r.hi %g)\n", i, region.ub[i], mpq_class(v[i] - mpq_class(region.ub[i])).get_d(), r.hi[i]); return false; }
  }
  for(const Leq& q : region.leqs) { if(v[q.x] - v[q.y] > mpq_class(q.k)) { if(getenv("XDBG")) printf("  xdbg: comparison above by %g\n", mpq_class(v[q.x] - v[q.y] - mpq_class(q.k)).get_d()); return false; } }
  return true;
}

/** T. The time breakdown of the nodes. */
static long parts_checked = 0, parts_bad = 0;
static double parts_sum[5] = {0, 0, 0, 0, 0};
static void check_parts(const Result& r, int t, const char* what) {
  ++parts_checked;
  const double sum = r.setup_seconds + r.build_seconds + r.solve_seconds + r.teardown_seconds;
  const bool solved = r.status == FOUND || r.status == NONE || r.status == CLOSED || r.status == UNCERTIFIED || r.status == LIMIT;
  bool ok = r.setup_seconds >= 0 && r.build_seconds >= 0 && r.solve_seconds >= 0 && r.teardown_seconds >= 0
    && sum <= r.seconds * (1 + 1e-9) + 1e-6;
  /** Solved: SCIP set up and ran (a node shown empty from its bounds never calls `SCIPsolve`). */
  if(solved && r.binaries >= 0 && r.solve_seconds > 0) { ok = ok && r.setup_seconds > 0; }
  if(!ok) {
    if(parts_bad < 5) {
      printf("instance %d (%s): time parts %g + %g + %g + %g for %g s (%s)\n", t, what, r.setup_seconds, r.build_seconds,
        r.solve_seconds, r.teardown_seconds, r.seconds, name_of_status(r.status));
    }
    ++parts_bad;
  }
  parts_sum[0] += r.setup_seconds; parts_sum[1] += r.build_seconds; parts_sum[2] += r.solve_seconds;
  parts_sum[3] += r.teardown_seconds; parts_sum[4] += r.seconds;
}

int main(int argc, char** argv) {
  if(argc > 1 && std::string(argv[1]) == worker_flag()) { return worker_main(); }
  const int instances = argc > 1 ? std::atoi(argv[1]) : 60;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 rng(seed);
  Options opt;
  opt.time_limit = 30.0;
  opt.margin = 1e-6;
  /** A-G and P check the points rounded to floats (`-scip_cex float`); X the exact ones. */
  opt.exact_cex = false;
  long exact_found = 0, exact_bad = 0, exact_missed = 0, float_found = 0;
  long paths[kNumCexPaths] = {};
  int failures = 0;
  int by[7] = {0, 0, 0, 0, 0, 0, 0};
  int by_split[7] = {0, 0, 0, 0, 0, 0, 0};
  int robust = 0, robust_found = 0;
  int by_prove[kNumStatus] = {}, by_prove_split[kNumStatus] = {};
  Options popt = opt;
  popt.prove = true;
  std::atomic<bool> no_cancel{false};
  /** Q. */
  long pre_points = 0, pre_bad = 0, pre_nodes = 0, pre_mismatch = 0, pre_decided = 0, pre_empty = 0;
  long pre_binaries_without = 0, pre_binaries_with = 0;
  double bigm_interval = 0.0, bigm_pre = 0.0;
  std::vector<Instance> all;
  for(int t = 0; t < instances; ++t) {
    Instance I = make_instance(rng);
    const Net& net = I.net;
    const int n0 = net.num_inputs();
    // D. count_unstable.
    {
      int expect = 0;
      for(int l = 1; l < net.num_layers(); ++l) {
        if(!net.layers[l].has_relu) { continue; }
        for(int j = 0; j < net.layers[l].size; ++j) {
          const int i = net.layers[l].base + j;
          expect += (I.lb[i] < FLT_MIN && FLT_MIN < I.ub[i]) ? 1 : 0;
        }
      }
      if(count_unstable(net, I.lb.data(), I.ub.data()) != expect) {
        printf("instance %d: count_unstable mismatch\n", t); ++failures;
      }
    }
    Result r = solve_node(net, I.region, I.lb.data(), I.ub.data(), opt, no_cancel);
    check_parts(r, t, "search");
    by[r.status]++;
    /** The region rounded outward, as `apply_disjunct` (a little larger than the inner one). */
    Region R = I.region;
    auto down = [](double v) { return std::isfinite(v) ? v - 1e-7 * (1.0 + std::fabs(v)) : v; };
    auto up = [](double v) { return std::isfinite(v) ? v + 1e-7 * (1.0 + std::fabs(v)) : v; };
    for(double v : R.lb) { R.olb.push_back(down(v)); }
    for(double v : R.ub) { R.oub.push_back(up(v)); }
    for(const Leq& q : R.leqs) { R.oleqs.push_back(Leq{q.x, q.y, up(q.k)}); }
    // X. The exact counterexamples, in the search and the proof modes.
    for(int mode = 0; mode < 2; ++mode) {
      Options xopt = mode == 0 ? opt : popt;
      xopt.exact_cex = true;
      const Region& XR = mode == 0 ? I.region : R;
      const Result fr = solve_node(net, XR, I.lb.data(), I.ub.data(), mode == 0 ? opt : popt, no_cancel);
      const Result xr = solve_node(net, XR, I.lb.data(), I.ub.data(), xopt, no_cancel);
      float_found += fr.status == FOUND;
      /** The path of the solutions: float with `-scip_cex float`; exact in the search mode with `exact`. */
      if(fr.cex_path != CEX_NONE && fr.cex_path != CEX_FLOAT) { printf("instance %d: a float solution of path %s\n", t, name_of_cex_path(fr.cex_path)); ++exact_bad; }
      if(xr.status == FOUND && mode == 0 && xr.cex_path != CEX_EXACT) { printf("instance %d: an exact solution of path %s\n", t, name_of_cex_path(xr.cex_path)); ++exact_bad; }
      if(xr.status == FOUND && (xr.cex_path == CEX_EXACT) == xr.exact.empty()) { printf("instance %d: path %s with %s point\n", t, name_of_cex_path(xr.cex_path), xr.exact.empty() ? "no exact" : "an exact"); ++exact_bad; }
      ++paths[xr.cex_path];
      if(xr.status == FOUND) {
        ++exact_found;
        /** Empty `exact`: the proof mode relaxed a ReLU, and the point was checked by the strict test (A). */
        const bool good = xr.exact.empty()
          ? margin_of(I.region, n0, eval(net, std::vector<double>(xr.lo.begin(), xr.lo.begin() + n0))) >= -1e-9
          : exact_ok(net, I.region, I.lb.data(), I.ub.data(), xr);
        if(!good) {
          if(exact_bad < 5) { printf("instance %d: an exact point that is not a counterexample (mode %d)\n", t, mode); }
          ++exact_bad;
        }
      }
      /** In the proof mode (outer region), a solution may lie outside the inner region: not counted. */
      if(mode == 0 && (fr.status == FOUND || fr.status == UNCERTIFIED) && xr.status != FOUND) {
        if(exact_missed < 5) { printf("instance %d: %s with floats, %s exactly (mode %d)\n", t, name_of_status(fr.status), name_of_status(xr.status), mode); }
        ++exact_missed;
      }
    }
    // P. The proof mode on the node.
    {
      Result p = solve_node(net, R, I.lb.data(), I.ub.data(), popt, no_cancel);
      check_parts(p, t, "proof");
      by_prove[p.status]++;
      if(p.status == CLOSED && I.best_sampled >= 0.0) {
        printf("instance %d: closed, but a sampled point has margin %g\n", t, I.best_sampled); ++failures;
      }
      if(p.status == CLOSED && r.status == FOUND) { printf("instance %d: closed, but found in the search mode\n", t); ++failures; }
      if(p.status == CLOSED && I.best_sampled >= 1e-3) { printf("instance %d: a robust node is closed\n", t); ++failures; }
      if(p.status == FAILED || p.status == UNSUPPORTED) { printf("instance %d: the proof mode gives %s\n", t, name_of_status(p.status)); ++failures; }
      if(p.status == FOUND) {
        std::vector<double> px(p.lo.begin(), p.lo.begin() + n0);
        const double pm = margin_of(I.region, n0, eval(net, px));
        if(!(pm >= -1e-9)) { printf("instance %d: the proof mode found a point of margin %g\n", t, pm); ++failures; }
      }
    }
    // Q. The bounds of the pre-activations from the GPU (`-scip_pre gpu`).
    {
      const int N = net.num_neurons;
      NStore st(AType{0}, N);
      for(int i = 0; i < N; ++i) {
        float l = I.lb[i], u = I.ub[i];
        if(std::isfinite(R.olb[i])) { l = std::max(l, battery::rd_cast<float>(R.olb[i])); }
        if(std::isfinite(R.oub[i])) { u = std::min(u, battery::ru_cast<float>(R.oub[i])); }
        st.embed(i, local_itv(LB2(l), UB2(u)));
      }
      Prop qprop;
      for(const Leq& c : R.oleqs) { qprop.leqs.push_back(NeuronLeq{c.x, c.y, battery::ru_cast<float>(c.k)}); }
      Propagator P(net, qprop, false, false);
      P.backward = 2;
      P.bwd.rows = 4;
      P(st);
      std::fesetround(FE_TONEAREST);
      if(!st.is_bot()) {
        std::vector<int> index;
        const int np = relu_index(net, index);
        const auto sc = P.scratch();
        std::vector<float> slb(N), sub(N), plb(np), pub(np);
        for(int i = 0; i < N; ++i) {
          slb[i] = st[i].lb().value();
          sub[i] = st[i].ub().value();
          if(index[i] >= 0) { plb[index[i]] = battery::rd_cast<float>(sc.p_lb[i]); pub[index[i]] = battery::ru_cast<float>(sc.p_ub[i]); }
        }
        /** Soundness of the bounds: the sampled points of the node within the outer region. */
        Region RO = I.region;
        RO.lb = R.olb; RO.ub = R.oub; RO.leqs = R.oleqs;
        std::uniform_real_distribution<double> u01(0.0, 1.0);
        for(int t2 = 0; t2 < 300; ++t2) {
          std::vector<double> x(n0), pre;
          for(int k = 0; k < n0; ++k) { x[k] = slb[k] + u01(rng) * (sub[k] - slb[k]); }
          const std::vector<double> v = eval(net, x, &pre);
          if(margin_of(RO, n0, v) < 0.0) { continue; }
          ++pre_points;
          for(int i = 0; i < N; ++i) {
            if(index[i] < 0) { continue; }
            const double tol = 1e-6 * (1.0 + std::fabs(pre[i]));
            if(pre[i] < plb[index[i]] - tol || pre[i] > pub[index[i]] + tol) {
              if(pre_bad < 5) { printf("instance %d: pre-activation %d = %.9g outside the GPU bounds [%.9g, %.9g]\n", t, i, pre[i], plb[index[i]], pub[index[i]]); }
              ++pre_bad;
              break;
            }
          }
        }
        /** The answers with and without the bounds, in the search, proof and exact modes. */
        for(int mode = 0; mode < 3; ++mode) {
          Options qopt = mode == 1 ? popt : opt;
          if(mode == 2) { qopt.exact_cex = true; }
          const Region& QR = mode == 1 ? R : I.region;
          const Result r0 = solve_node(net, QR, slb.data(), sub.data(), qopt, no_cancel);
          const Result r1 = solve_node(net, QR, slb.data(), sub.data(), plb.data(), pub.data(), qopt, no_cancel);
          ++pre_nodes;
          pre_binaries_without += r0.binaries;
          pre_binaries_with += r1.binaries;
          pre_decided += r1.decided_by_pre;
          bigm_interval += r1.bigm_interval;
          bigm_pre += r1.bigm_pre;
          if(r1.bigm_pre > r1.bigm_interval * (1 + 1e-12) + 1e-12) {
            printf("instance %d (mode %d): the GPU bounds loosen the big-M (%g > %g)\n", t, mode, r1.bigm_pre, r1.bigm_interval); ++failures;
          }
          pre_empty += (r1.status == NONE || r1.status == CLOSED) && r1.binaries == 0 && r0.binaries > 0;
          auto solution = [](Status s) { return s == FOUND || s == UNCERTIFIED; };
          auto proved = [](Status s) { return s == NONE || s == CLOSED; };
          if((solution(r0.status) && proved(r1.status)) || (proved(r0.status) && solution(r1.status))) {
            if(pre_mismatch < 5) { printf("instance %d (mode %d): %s without the GPU bounds, %s with them\n", t, mode, name_of_status(r0.status), name_of_status(r1.status)); }
            ++pre_mismatch;
          }
          if(r1.binaries > r0.binaries) {
            printf("instance %d (mode %d): %d binaries with the GPU bounds, %d without\n", t, mode, r1.binaries, r0.binaries); ++failures;
          }
          if(r1.status == FAILED || r1.status == UNSUPPORTED) { printf("instance %d (mode %d): %s with the GPU bounds\n", t, mode, name_of_status(r1.status)); ++failures; }
          if(r1.status == FOUND) {
            const bool good = (mode == 2 && !r1.exact.empty())
              ? exact_ok(net, I.region, slb.data(), sub.data(), r1)
              : margin_of(I.region, n0, eval(net, std::vector<double>(r1.lo.begin(), r1.lo.begin() + n0))) >= -1e-9;
            if(!good) { printf("instance %d (mode %d): a point found with the GPU bounds is not a counterexample\n", t, mode); ++failures; }
          }
          if(mode == 1 && r1.status == CLOSED && I.best_sampled >= 0.0) {
            printf("instance %d: closed with the GPU bounds, but a sampled point has margin %g\n", t, I.best_sampled); ++failures;
          }
        }
      }
    }
    if(r.status == FOUND) {
      // A. The point, evaluated again.
      std::vector<double> x(r.lo.begin(), r.lo.begin() + n0);
      const std::vector<double> v = eval(net, x);
      bool in = true;
      for(int k = 0; k < n0; ++k) {
        in = in && x[k] >= I.region.lb[k] && x[k] <= I.region.ub[k] && x[k] >= I.lb[k] && x[k] <= I.ub[k]
          && r.lo[k] == r.hi[k];
      }
      const double m = margin_of(I.region, n0, v);
      if(!in || !(m >= -1e-9)) {
        printf("instance %d: found a point that is not a counterexample (in node %d, margin %g)\n", t, in ? 1 : 0, m);
        ++failures;
      }
      // F. The strict test rejects the point when one constraint is moved just past it (by 1e-7), and
      //    accepts it when all are relaxed by 1e-3.
      std::vector<double> lo, hi;
      auto expect = [&](const Region& r2, bool ok, const char* what) {
        if(strict_check(net, r2, x, lo, hi) != ok) {
          printf("instance %d: the strict test %s the point (%s)\n", t, ok ? "rejects" : "accepts", what);
          ++failures;
        }
      };
      Region relaxed = I.region;
      for(int i = n0; i < net.num_neurons; ++i) {
        if(std::isfinite(relaxed.lb[i])) { relaxed.lb[i] = v[i] - 1e-3; }
        if(std::isfinite(relaxed.ub[i])) { relaxed.ub[i] = v[i] + 1e-3; }
      }
      for(Leq& q : relaxed.leqs) { q.k = v[q.x] - v[q.y] + 1e-3; }
      expect(relaxed, true, "relaxed");
      for(int i = n0; i < net.num_neurons; ++i) {
        if(std::isfinite(I.region.lb[i])) { Region r2 = relaxed; r2.lb[i] = v[i] + 1e-7; expect(r2, false, "lower bound"); }
        if(std::isfinite(I.region.ub[i])) { Region r2 = relaxed; r2.ub[i] = v[i] - 1e-7; expect(r2, false, "upper bound"); }
      }
      for(size_t q = 0; q < relaxed.leqs.size(); ++q) {
        Region r2 = relaxed; r2.leqs[q].k = v[r2.leqs[q].x] - v[r2.leqs[q].y] - 1e-7; expect(r2, false, "comparison");
      }
    }
    if(r.status == NONE && I.best_sampled >= opt.margin + 1e-7) {
      printf("instance %d: none, but a sampled point has margin %g\n", t, I.best_sampled);
      ++failures;
    }
    if(I.best_sampled >= 1e-3) {
      ++robust;
      if(r.status == FOUND) { ++robust_found; }
      else {
        printf("instance %d: a sampled point has margin %g but SCIP answers %s (margin %g)\n", t, I.best_sampled, name_of_status(r.status), r.margin);
        ++failures;
      }
    }
    // G. The node of ReLU splits at `jet_split_point()` (`y <= tau` or `y >= tau` for the unstable ReLUs, as
    //    the branches of `-split_on relu`) and with huge or infinite bounds on the hidden neurons (as a store
    //    that propagated little): SCIP answers (no error), and a point found is a counterexample.
    {
      std::vector<float> slb = I.lb, sub = I.ub;
      const float tau = FLT_MIN;
      int flip = 0;
      for(int l = 1; l < net.num_layers(); ++l) {
        if(!net.layers[l].has_relu) { continue; }
        for(int j = 0; j < net.layers[l].size; ++j) {
          const int i = net.layers[l].base + j;
          if(slb[i] < tau && tau < sub[i]) {
            if((flip++ % 2) == 0) { sub[i] = tau; } else { slb[i] = tau; }
          }
          else if(flip % 3 == 0) { sub[i] = 3e38f; }
          else if(flip % 3 == 1) { sub[i] = std::numeric_limits<float>::infinity(); }
        }
      }
      Result g = solve_node(net, I.region, slb.data(), sub.data(), opt, no_cancel);
      check_parts(g, t, "split");
      if(g.status == FAILED || g.status == UNSUPPORTED) {
        printf("instance %d: the split node gives %s\n", t, name_of_status(g.status));
        ++failures;
      }
      if(g.status == FOUND) {
        std::vector<double> gx(g.lo.begin(), g.lo.begin() + n0);
        const double gm = margin_of(I.region, n0, eval(net, gx));
        if(!(gm >= -1e-9)) { printf("instance %d: the split node found a point of margin %g\n", t, gm); ++failures; }
      }
      by_split[g.status]++;
      Result pg = solve_node(net, R, slb.data(), sub.data(), popt, no_cancel);
      by_prove_split[pg.status]++;
      if(pg.status == FAILED || pg.status == UNSUPPORTED) {
        printf("instance %d: the split node gives %s in the proof mode\n", t, name_of_status(pg.status)); ++failures;
      }
      if(pg.status == CLOSED && g.status == FOUND) { printf("instance %d: the split node is closed but found\n", t); ++failures; }
      /** X on the split nodes, in the proof mode: the ReLUs split at `jet_split_point()` are relaxed, so
       * the exact path must give way to the strict test (`relaxed`). */
      {
        Options xp = popt;
        xp.exact_cex = true;
        const Result xg = solve_node(net, R, slb.data(), sub.data(), xp, no_cancel);
        ++paths[xg.cex_path];
        if(xg.status == FOUND) {
          const bool good = xg.exact.empty()
            ? margin_of(I.region, n0, eval(net, std::vector<double>(xg.lo.begin(), xg.lo.begin() + n0))) >= -1e-9
            : exact_ok(net, I.region, slb.data(), sub.data(), xg);
          if(!good) { printf("instance %d: the split node gives a wrong point (path %s)\n", t, name_of_cex_path(xg.cex_path)); ++exact_bad; }
        }
      }
    }
    if(t < 5) {
      printf("instance %d: %d inputs, %d neurons, %d binaries: %s in %.3fs (SCIP margin %g, sampled %g)\n", t, n0, net.num_neurons,
        r.binaries, name_of_status(r.status), r.seconds, r.margin, I.best_sampled);
    }
    all.push_back(std::move(I));
  }
  printf("solve_node: %d instances: found %d, none %d, limit %d, uncertified %d, unsupported %d, failed %d; robust %d (found %d)\n",
    instances, by[FOUND], by[NONE], by[LIMIT], by[UNCERTIFIED], by[UNSUPPORTED], by[FAILED], robust, robust_found);
  printf("split nodes: found %d, none %d, limit %d, uncertified %d\n", by_split[FOUND], by_split[NONE], by_split[LIMIT], by_split[UNCERTIFIED]);
  printf("proof mode: found %d, closed %d, limit %d, uncertified %d, failed %d; split nodes: found %d, closed %d, limit %d, uncertified %d\n",
    by_prove[FOUND], by_prove[CLOSED], by_prove[LIMIT], by_prove[UNCERTIFIED], by_prove[FAILED],
    by_prove_split[FOUND], by_prove_split[CLOSED], by_prove_split[LIMIT], by_prove_split[UNCERTIFIED]);
  if(by_prove[CLOSED] == 0) { printf("no node closed in the proof mode\n"); ++failures; }
  printf("exact counterexamples: %ld found (%ld with floats), %ld not counterexamples, %ld missed; solutions by path: exact %ld, float %ld, relaxed %ld, outside %ld\n",
    exact_found, float_found, exact_bad, exact_missed, paths[CEX_EXACT], paths[CEX_FLOAT], paths[CEX_RELAXED], paths[CEX_OUTSIDE]);
  failures += exact_bad + exact_missed + (exact_found == 0);
  printf("time breakdown: %ld nodes (%ld inconsistent), mean %.2f ms = setup %.2f + build %.2f + solve %.2f + teardown %.2f (+ the rest)\n",
    parts_checked, parts_bad, 1e3 * parts_sum[4] / std::max(1L, parts_checked), 1e3 * parts_sum[0] / std::max(1L, parts_checked),
    1e3 * parts_sum[1] / std::max(1L, parts_checked), 1e3 * parts_sum[2] / std::max(1L, parts_checked),
    1e3 * parts_sum[3] / std::max(1L, parts_checked));
  failures += parts_bad;
  printf("GPU bounds of the pre-activations: %ld sampled points checked (%ld outside), %ld nodes, binaries %ld without and %ld with them (%ld ReLUs decided by them), big-M sum(-l) %.4g by intervals and %.4g with them (%.1f%%), %ld nodes shown empty, %ld disagreements\n",
    pre_points, pre_bad, pre_nodes, pre_binaries_without, pre_binaries_with, pre_decided, bigm_interval, bigm_pre,
    bigm_interval > 0 ? 100.0 * bigm_pre / bigm_interval : 100.0, pre_empty, pre_mismatch);
  failures += pre_bad + pre_mismatch + (pre_points == 0);
  if(by[FAILED] > 0 || by[UNSUPPORTED] > 0) { ++failures; }

  // E. The Manager: the nodes of one network (sub-boxes of one instance), with 1 and 4 workers.
  int manager_runs = 0;
  for(int t = 0; t < std::min(instances, 12); ++t) {
    const Instance& I = all[t];
    const Net& net = I.net;
    const int n0 = net.num_inputs();
    // 8 nodes: the box split along its widest input, then halves again.
    std::vector<Job> jobs;
    std::vector<int> alone;
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    for(int p = 0; p < 8; ++p) {
      std::vector<double> lo(net.num_neurons), hi(net.num_neurons);
      for(int k = 0; k < n0; ++k) {
        const double a = I.lb[k], b = I.ub[k];
        const double c0 = a + (b - a) * (p / 8.0), c1 = a + (b - a) * ((p + 1) / 8.0);
        lo[k] = (k == 0) ? (float)c0 : a; hi[k] = (k == 0) ? (float)c1 : b;
        if(lo[k] > hi[k]) { std::swap(lo[k], hi[k]); }
      }
      SeqGroup g;
      jet::candidates::evaluate(g, net, lo.data(), hi.data());
      Job j;
      j.dnf = 0; j.seq = (unsigned long long)p;
      j.lb.resize(net.num_neurons); j.ub.resize(net.num_neurons);
      for(int i = 0; i < net.num_neurons; ++i) { j.lb[i] = battery::rd_cast<float>(lo[i]); j.ub[i] = battery::ru_cast<float>(hi[i]); }
      alone.push_back((int)solve_node(net, I.region, j.lb.data(), j.ub.data(), opt, no_cancel).status);
      jobs.push_back(j);
    }
    const bool any = std::count(alone.begin(), alone.end(), (int)FOUND) > 0;
    for(int threads : {1, 4}) {
      std::atomic<int> callbacks{0};
      HostNet hnet(net);
      Manager m(hnet, threads, opt, [&]() { callbacks++; });
      m.add_region(0, I.region);
      for(const Job& j : jobs) { Job c = j; m.submit(std::move(c)); }
      m.wait_idle([]() { return true; });
      const bool found = m.found();
      if(found != any || callbacks.load() != (found ? 1 : 0)) {
        printf("manager %d (%d workers): found %d, expected %d (callbacks %d)\n", t, threads, found ? 1 : 0, any ? 1 : 0, callbacks.load());
        ++failures;
      }
      if(found) {
        const std::vector<double> flo = m.found_lo();
        std::vector<double> x(flo.begin(), flo.begin() + n0), lo, hi;
        if(m.found_dnf() != 0 || !strict_check(net, I.region, x, lo, hi)) {
          printf("manager %d: the counterexample fails the strict test\n", t);
          ++failures;
        }
      }
      m.shutdown();
      ++manager_runs;
    }
  }
  printf("manager: %d runs\n", manager_runs);
  if(failures == 0) { printf("all checks passed\n"); return 0; }
  printf("%d failures\n", failures);
  return 1;
}
