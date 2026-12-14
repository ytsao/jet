// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-forward_only`, `-jet_interval_prop` and `-jet_sym_root_only` (`-arch jet`), with the real deductions of
// JET (`jet_affine_v2.hpp`, the residual deduction of `search_replay_common.hpp`, a mirror of
// `FastNNRelu::deduce_add`) and the real symbolic pass (`jet_symbolic.hpp`).
//
// On random ReLU networks (chains, and DAGs with a residual layer), random input boxes and properties
// (`Y0 <= c`, and sometimes `Y0 - Y1 <= k`), for the eight propagations
//   fixpoint / forward  x  interval only / with the symbolic rounds / with the symbolic rounds at the root only,
//   and the interval propagation forward with the symbolic rounds that clip (`-jet_interval_prop forward
//   -jet_symbolic`, at every node or at the root only), and one symbolic round (`-jet_sym_rounds 1`) with and
//   without the interval propagation after it (`-jet_sym_skip_final_interval`), and the forward and backward
//   sweeps without fixpoint (`-jet_interval_prop forward_backward`), alone, with one symbolic round and no
//   interval propagation after it, and alternated with the symbolic rounds until a round changes nothing,
// it checks
//   1. on single nodes (the root box and random sub-boxes): soundness (every sampled solution of the box
//      is in the store, and a box proved empty has none); that the forward propagations never change
//      the input box; that the forward interval propagation never proves a box empty that the fixpoint
//      does not, and is never tighter on a neuron (its deductions are a subset of those of the fixpoint);
//      that the forward and backward sweeps lie between the two: included in the forward interval
//      propagation, and containing the interval fixpoint;
//   2. on a depth-first search that splits the widest input in two halves down to `eps` (the middle of
//      the box is then tried), as `-split_on input`: no `unsat` on an instance with a sampled solution,
//      and every `sat` point is a solution. With the symbolic rounds at the root only, the root is
//      propagated with them, and every other node with the interval fixpoint only, starting from the
//      store of its parent (`gpu_root_symbolic`, then `gpu_fbarebones_solve`).
// It reports, per propagation, how many boxes are proved empty, the mean width of the outputs relative
// to the fixpoint with the symbolic rounds (median), and the answers and nodes of the search.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/forward_only_test.cpp -o forward_only_test
//   ./forward_only_test [instances=200] [seed=1]

#include "search_replay_common.hpp"
#include <functional>

/** `forward`: `-forward_only`; `interval_forward`: `-jet_interval_prop forward`. */
struct Mode { const char* name; bool forward; bool interval_forward; bool sym; bool root_only; int rounds = 0; bool skip_final = false; bool fb = false; };
static const Mode modes[] = {
  {"fixpoint, interval", false, false, false, false},
  {"forward, interval", true, false, false, false},
  {"fixpoint + symbolic", false, false, true, false},
  {"fixpoint + symbolic at the root", false, false, true, true},
  {"forward + symbolic", true, false, true, false},
  {"forward + symbolic at the root", true, false, true, true},
  {"itv forward + symbolic (clip)", false, true, true, false},
  {"itv forward + symbolic (clip), root", false, true, true, true},
  {"fixpoint + symbolic R1", false, false, true, false, 1, false},
  {"fixpoint + symbolic R1, skip final", false, false, true, false, 1, true},
  {"itv forward + symbolic R1", false, true, true, false, 1, false},
  {"itv forward + symbolic R1, skip final", false, true, true, false, 1, true},
  {"fwd-bwd, interval", false, false, false, false, 0, false, true},
  {"fwd-bwd + symbolic R1, skip final", false, false, true, false, 1, true, true},
  {"fwd-bwd + symbolic", false, false, true, false, 0, false, true}};
constexpr int NM = sizeof(modes) / sizeof(modes[0]);

static double median(std::vector<double> v) {
  if(v.empty()) { return 0; }
  std::sort(v.begin(), v.end());
  return v.size() % 2 ? v[v.size() / 2] : (v[v.size() / 2 - 1] + v[v.size() / 2]) / 2;
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 200;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  const long node_limit = 4000;
  std::mt19937 gen(seed);
  long unsound = 0, inputs_changed = 0, forward_tighter = 0, forward_empty_only = 0;
  long boxes = 0, empty[NM] = {0};
  std::vector<double> width_ratio[NM];
  long sym_forward_empty_only = 0, skip_final_not_contained = 0, skip_final_bot_mismatch = 0;
  long fb_not_between = 0, fb_strictly_between = 0;
  long answers[NM][4] = {{0}}, nodes[NM] = {0}, with_solution = 0;

  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + (int)(gen() % 4);
    Net net = make_net(gen, n0, 3 + (int)(gen() % 5), 2 + (int)(gen() % 2), (t % 2) == 1, 2 + (int)(gen() % 2));
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.05, 0.5), u01(0, 1);
    std::vector<double> lo(n0), hi(n0);
    NStore root(AType{0}, net.num_neurons);
    double max_width = 0;
    for(int i = 0; i < n0; ++i) {
      const double c = uc(gen), w = uw(gen);
      lo[i] = (float)(c - w); hi[i] = (float)(c + w);
      max_width = std::max(max_width, hi[i] - lo[i]);
      root.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
    }
    std::vector<std::vector<double>> samples;
    for(int s = 0; s < 4000; ++s) {
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(gen); }
      samples.push_back(eval(net, x));
    }
    const LayerInfo& O = net.layers[net.output_layer];
    const int y0 = O.base, y1 = O.base + 1;
    std::vector<double> ys;
    for(auto& v : samples) { ys.push_back(v[y0]); }
    std::sort(ys.begin(), ys.end());
    /** `Y0 <= c`: below every sample (often unsat), or at a low quantile (sat, with few solutions). */
    const double q = (t % 3 == 0) ? -0.02 : (t % 3 == 1 ? 0.0005 : 0.05);
    const float c0 = q < 0 ? (float)(ys.front() + q * (ys.back() - ys.front())) : (float)ys[(size_t)(q * (ys.size() - 1))];
    root.embed(y0, local_itv(LB2::top(), UB2(c0)));
    Prop prop;
    if(t % 4 == 0) {
      std::vector<double> d;
      for(auto& v : samples) { d.push_back(v[y0] - v[y1]); }
      std::sort(d.begin(), d.end());
      prop.leqs.push_back(NeuronLeq{y0, y1, (float)d[d.size() / 2]});
    }
    auto is_solution = [&](const std::vector<double>& v, double tol) {
      bool sol = v[y0] <= (double)c0 + tol;
      for(const NeuronLeq& c : prop.leqs) { sol = sol && v[c.x] - v[c.y] <= (double)c.k + tol; }
      return sol;
    };
    bool has_solution = false;
    for(auto& v : samples) { has_solution = has_solution || is_solution(v, 0.0); }
    with_solution += has_solution;

    /** 1. Single nodes: the root box, then random sub-boxes. */
    for(int bx = 0; bx < 8; ++bx) {
      std::fesetround(FE_TONEAREST);
      std::vector<double> l(n0), h(n0);
      for(int i = 0; i < n0; ++i) {
        if(bx == 0) { l[i] = lo[i]; h[i] = hi[i]; continue; }
        const double w = (hi[i] - lo[i]) * (0.05 + 0.5 * u01(gen));
        const double a = lo[i] + (hi[i] - lo[i] - w) * u01(gen);
        l[i] = (float)a; h[i] = std::min(hi[i], (double)(float)(a + w));
        if(h[i] < l[i]) { h[i] = l[i]; }
      }
      NStore box(root);
      for(int i = 0; i < n0; ++i) { box.embed(i, local_itv(LB2((float)l[i]), UB2((float)h[i]))); }
      ++boxes;
      std::vector<NStore> result;
      for(int m = 0; m < NM; ++m) {
        NStore st(box);
        Propagator propagate(net, prop, modes[m].sym, false, modes[m].forward, modes[m].interval_forward);  // a single node is a root
        propagate.max_rounds = modes[m].rounds;
        propagate.skip_final_interval = modes[m].skip_final;
        propagate.interval_forward_backward = modes[m].fb;
        propagate(st);
        std::fesetround(FE_TONEAREST);
        result.push_back(st);
        empty[m] += st.is_bot();
        if(modes[m].forward && !st.is_bot()) {
          for(int i = 0; i < n0; ++i) {
            if(st[i].lb().value() != box[i].lb().value() || st[i].ub().value() != box[i].ub().value()) { ++inputs_changed; break; }
          }
        }
        /** Soundness on the sampled points of the box. */
        for(auto& v : samples) {
          bool in = true;
          for(int i = 0; i < n0; ++i) { in = in && v[i] >= l[i] && v[i] <= h[i]; }
          if(!in || !is_solution(v, -1e-6)) { continue; }
          if(st.is_bot()) {
            if(unsound < 5) { printf("  UNSOUND: %s, instance %d box %d proved empty with a solution\n", modes[m].name, t, bx); }
            ++unsound;
            break;
          }
          for(int i = 0; i < net.num_neurons; ++i) {
            const double tol = 1e-5 * (1.0 + std::fabs(v[i]));
            if(v[i] < st[i].lb().value() - tol || v[i] > st[i].ub().value() + tol) {
              if(unsound < 5) { printf("  UNSOUND: %s, instance %d box %d, neuron %d = %g outside [%g, %g]\n", modes[m].name, t, bx, i, v[i], st[i].lb().value(), st[i].ub().value()); }
              ++unsound;
              break;
            }
          }
        }
      }
      /** The forward interval propagation against the interval fixpoint (modes 1 and 0). */
      if(result[1].is_bot() && !result[0].is_bot()) { ++forward_empty_only; }
      if(!result[0].is_bot() && !result[1].is_bot()) {
        for(int i = 0; i < net.num_neurons; ++i) {
          if(result[1][i].lb().value() > result[0][i].lb().value() || result[1][i].ub().value() < result[0][i].ub().value()) { ++forward_tighter; break; }
        }
      }
      if(result[4].is_bot() && !result[2].is_bot()) { ++sym_forward_empty_only; }
      /** The sweeps (mode 12) lie between the interval fixpoint (mode 0) and the forward interval
       * propagation (mode 1): the fixpoint is below every composition of the propagators. */
      {
        const NStore &fp = result[0], &fb = result[12], &fw = result[1];
        bool ok = !(fb.is_bot() && !fp.is_bot()) && !(fw.is_bot() && !fb.is_bot());
        bool strict = false;
        if(ok && !fb.is_bot()) {
          for(int i = 0; i < net.num_neurons; ++i) {
            const auto l = fb[i].lb().value(), u = fb[i].ub().value();
            if(!fp.is_bot() && (fp[i].lb().value() < l || fp[i].ub().value() > u)) { ok = false; break; }
            if(l < fw[i].lb().value() || u > fw[i].ub().value()) { ok = false; break; }
            strict = strict || l > fw[i].lb().value() || u < fw[i].ub().value();
          }
        }
        fb_not_between += !ok;
        fb_strictly_between += ok && strict;
      }
      /** One symbolic round with the interval propagation after it (modes 8, 10) is the same state as
       * without (modes 9, 11), then more deductions: it is included in it. */
      for(int m : {8, 10}) {
        const NStore& with = result[m];
        const NStore& without = result[m + 1];
        if(with.is_bot() || without.is_bot()) { skip_final_bot_mismatch += without.is_bot() && !with.is_bot(); continue; }
        for(int i = 0; i < net.num_neurons; ++i) {
          if(with[i].lb().value() < without[i].lb().value() || with[i].ub().value() > without[i].ub().value()) { ++skip_final_not_contained; break; }
        }
      }
      /** Output widths relative to the fixpoint with the symbolic rounds (mode 2). */
      if(!result[2].is_bot()) {
        for(int m = 0; m < NM; ++m) {
          if(result[m].is_bot()) { continue; }
          double w = 0, w2 = 0;
          for(int j = 0; j < O.size; ++j) {
            w += (double)result[m][O.base + j].ub().value() - result[m][O.base + j].lb().value();
            w2 += (double)result[2][O.base + j].ub().value() - result[2][O.base + j].lb().value();
          }
          if(w2 > 1e-12 && std::isfinite(w) && std::isfinite(w2)) { width_ratio[m].push_back(w / w2); }
        }
      }
    }

    /** 2. The search: split the widest input in two halves down to `eps`, then try the middle. */
    const float eps = (float)(0.02 * max_width);
    for(int m = 0; m < NM; ++m) {
      Propagator at_root(net, prop, modes[m].sym, false, modes[m].forward, modes[m].interval_forward);
      Propagator below(net, prop, modes[m].sym && !modes[m].root_only, false, modes[m].forward, modes[m].interval_forward);
      at_root.max_rounds = below.max_rounds = modes[m].rounds;
      at_root.skip_final_interval = below.skip_final_interval = modes[m].skip_final;
      at_root.interval_forward_backward = below.interval_forward_backward = modes[m].fb;
      long count = 0;
      bool unknown_leaf = false;
      std::function<int(const NStore&, bool)> dfs = [&](const NStore& node, bool is_root) -> int {
        if(++count > node_limit) { return CUTOFF; }
        NStore st(node);
        if(is_root) { at_root(st); } else { below(st); }
        std::fesetround(FE_TONEAREST);
        if(st.is_bot()) { return UNSAT; }
        int widest = -1;
        float wbest = 0;
        for(int i = 0; i < n0; ++i) {
          const float w = st[i].ub().value() - st[i].lb().value();
          if(w > eps && w > wbest) { widest = i; wbest = w; }
        }
        if(widest == -1) {
          std::vector<double> x(n0);
          for(int i = 0; i < n0; ++i) { x[i] = battery::midpoint(st[i].lb().value(), st[i].ub().value()); }
          if(is_solution(eval(net, x), 0.0)) { return SAT; }
          unknown_leaf = true;
          return UNKNOWN;
        }
        const float lw = st[widest].lb().value(), hw = st[widest].ub().value(), mid = battery::midpoint(lw, hw);
        NStore a(st), b(st);
        a.embed(widest, local_itv(LB2(lw), UB2(mid)));
        b.embed(widest, local_itv(LB2(mid), UB2(hw)));
        const int ra = dfs(a, false);
        if(ra == SAT || ra == CUTOFF) { return ra; }
        const int rb = dfs(b, false);
        if(rb == SAT || rb == CUTOFF) { return rb; }
        return (ra == UNKNOWN || rb == UNKNOWN) ? UNKNOWN : UNSAT;
      };
      int ans = dfs(root, true);
      if(ans == UNSAT && unknown_leaf) { ans = UNKNOWN; }
      std::fesetround(FE_TONEAREST);
      ++answers[m][ans];
      nodes[m] += count;
      if(ans == UNSAT && has_solution) {
        if(unsound < 5) { printf("  UNSOUND: %s, instance %d answered unsat with a sampled solution\n", modes[m].name, t); }
        ++unsound;
      }
    }
  }

  std::fesetround(FE_TONEAREST);
  printf("instances: %d (%ld with a sampled solution), single nodes: %ld\n", instances, with_solution, boxes);
  printf("%-36s %8s %12s | %6s %6s %8s %7s %10s\n", "propagation", "empty", "out width", "unsat", "sat", "unknown", "cutoff", "nodes");
  for(int m = 0; m < NM; ++m) {
    printf("%-36s %8ld %12.3f | %6ld %6ld %8ld %7ld %10ld\n", modes[m].name, empty[m],
      median(width_ratio[m]),
      answers[m][UNSAT], answers[m][SAT], answers[m][UNKNOWN], answers[m][CUTOFF], nodes[m]);
  }
  printf("(single nodes are roots: the root-only modes equal the others there; out width: median of the total output width over the one of 'fixpoint + symbolic', on the nodes not empty for both)\n");
  printf("forward propagations changing the input box: %ld\n", inputs_changed);
  printf("forward interval tighter than the interval fixpoint on a neuron: %ld, empty only with forward: %ld\n", forward_tighter, forward_empty_only);
  printf("forward + symbolic empty where fixpoint + symbolic is not: %ld (not an error: the relaxations differ)\n", sym_forward_empty_only);
  printf("R1 with the final interval propagation not included in R1 without it: %ld, empty only without it: %ld\n",
    skip_final_not_contained, skip_final_bot_mismatch);
  printf("forward-backward sweeps not between the interval fixpoint and the forward propagation: %ld (strictly tighter than forward: %ld)\n",
    fb_not_between, fb_strictly_between);
  printf("unsound: %ld\n", unsound);
  return (unsound != 0 || inputs_changed != 0 || forward_tighter != 0 || forward_empty_only != 0
    || skip_final_not_contained != 0 || skip_final_bot_mismatch != 0 || fb_not_between != 0) ? 1 : 0;
}
