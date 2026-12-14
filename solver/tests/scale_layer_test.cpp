// Copyright 2026 Yi-Nung Tsao
//
// Host test of `LAYER_SCALE` (`-arch jet`): the elementwise layers `s_j * x_j + t_j` that
// `parse_network` builds from a `Mul`, `Add` or `Sub` by a constant, e.g. the normalization of the
// inputs of `cora_2024` (`x * 3.97 - 1.88`). With the deduction of the kernel (mirrored by
// `deduce_scale` of `search_replay_common.hpp`) and the real symbolic pass (`jet_symbolic.hpp`).
//
// On random ReLU networks whose inputs are normalized by a scale layer (one scale for all the inputs,
// as in `cora_2024`, or one per input, of any sign, sometimes 0), some with a hidden scale layer
// followed by a ReLU and some with a residual layer, random input boxes and properties (`Y0 <= c`,
// and sometimes `Y0 - Y1 <= k`), for the propagations
//   interval fixpoint, forward, forward_backward, and the fixpoint with the symbolic rounds (with and
//   without clipping, and one round without the final interval propagation),
// it checks
//   1. on single nodes (the root box and random sub-boxes): soundness (every sampled solution of the box
//      is in the store, and a box proved empty has none); that the forward propagation never changes
//      the input box;
//   2. on a depth-first search that splits the widest input in two halves down to `eps` (the middle of
//      the box is then tried): no `unsat` on an instance with a sampled solution, and every `sat`
//      point is a solution.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/scale_layer_test.cpp -o scale_layer_test
//   ./scale_layer_test [instances=200] [seed=1]

#include "search_replay_common.hpp"
#include <functional>

struct Mode { const char* name; bool forward_only; bool interval_forward; bool fb; bool sym; int rounds; bool skip_final; };
static const Mode modes[] = {
  {"fixpoint, interval", false, false, false, false, 0, false},
  {"forward, interval", true, false, false, false, 0, false},
  {"forward_backward, interval", false, false, true, false, 0, false},
  {"fixpoint + symbolic", false, false, false, true, 0, false},
  {"forward + symbolic (no clip)", true, false, false, true, 0, false},
  {"fixpoint + symbolic R1, skip final", false, false, false, true, 1, true},
  {"forward_backward + symbolic", false, false, true, true, 0, false}};
constexpr int NM = sizeof(modes) / sizeof(modes[0]);

/** A network whose inputs go through a scale layer first; `hidden_scale` adds a scale layer with a
 * ReLU after the first hidden layer, `residual` a residual layer after the second one. */
static Net make_scaled_net(std::mt19937& rng, int n0, int width, int depth, bool residual, bool hidden_scale,
  bool one_scale, int n_out)
{
  Net net;
  std::normal_distribution<double> nb(0.0, 0.1);
  std::uniform_real_distribution<double> us(0.2, 5.0), u01(0, 1);
  auto add_layer = [&](int kind, int size, int src0, int src1, bool relu) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      std::normal_distribution<double> nd(0.0, std::sqrt(2.0 / fin));
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back((float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    else if(kind == jet::symbolic::KIND_SCALE) {
      const double s0 = us(rng);
      for(int j = 0; j < size; ++j) {
        double s = one_scale ? s0 : us(rng) * (u01(rng) < 0.3 ? -1.0 : 1.0);
        if(!one_scale && u01(rng) < 0.1) { s = 0.0; }
        net.weights.push_back((float)s);
        net.biases.push_back((float)(one_scale ? -0.5 * s0 : nb(rng) * 5));
      }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  add_layer(jet::symbolic::KIND_INPUT, n0, -1, -1, false);
  int prev = add_layer(jet::symbolic::KIND_SCALE, n0, 0, -1, false);
  prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, true);
  if(hidden_scale) { prev = add_layer(jet::symbolic::KIND_SCALE, width, prev, -1, true); }
  const int skip = prev;
  for(int d = 1; d < depth; ++d) {
    prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, true);
    if(residual && d == 1) { prev = add_layer(jet::symbolic::KIND_ADD, width, prev, skip, true); }
  }
  net.output_layer = add_layer(jet::symbolic::KIND_AFFINE, n_out, prev, -1, false);
  return net;
}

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
  long unsound = 0, inputs_changed = 0, boxes = 0, empty[NM] = {0}, with_solution = 0;
  long answers[NM][4] = {{0}}, nodes[NM] = {0};
  std::vector<double> width_ratio[NM];

  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + (int)(gen() % 4);
    Net net = make_scaled_net(gen, n0, 3 + (int)(gen() % 5), 2 + (int)(gen() % 2), (t % 3) == 2, (t % 2) == 1,
      (t % 4) < 2, 2 + (int)(gen() % 2));
    std::uniform_real_distribution<double> uc(0, 1), uw(0.05, 0.3), u01(0, 1);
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
    auto make_propagator = [&](const Mode& m) {
      Propagator p(net, prop, m.sym, false, m.forward_only, false);
      p.interval_forward_backward = m.fb;
      p.max_rounds = m.rounds;
      p.skip_final_interval = m.skip_final;
      return p;
    };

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
        Propagator propagate = make_propagator(modes[m]);
        propagate(st);
        std::fesetround(FE_TONEAREST);
        result.push_back(st);
        empty[m] += st.is_bot();
        if(modes[m].forward_only && !st.is_bot()) {
          for(int i = 0; i < n0; ++i) {
            if(st[i].lb().value() != box[i].lb().value() || st[i].ub().value() != box[i].ub().value()) { ++inputs_changed; break; }
          }
        }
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
      /** Output widths relative to the interval fixpoint (mode 0). */
      if(!result[0].is_bot()) {
        for(int m = 0; m < NM; ++m) {
          if(result[m].is_bot()) { continue; }
          double w = 0, w0 = 0;
          for(int j = 0; j < O.size; ++j) {
            w += (double)result[m][O.base + j].ub().value() - result[m][O.base + j].lb().value();
            w0 += (double)result[0][O.base + j].ub().value() - result[0][O.base + j].lb().value();
          }
          if(w0 > 1e-12 && std::isfinite(w) && std::isfinite(w0)) { width_ratio[m].push_back(w / w0); }
        }
      }
    }

    /** 2. The search: split the widest input in two halves down to `eps`, then try the middle. */
    const float eps = (float)(0.02 * max_width);
    for(int m = 0; m < NM; ++m) {
      Propagator propagate = make_propagator(modes[m]);
      long count = 0;
      bool unknown_leaf = false;
      std::function<int(const NStore&)> dfs = [&](const NStore& node) -> int {
        if(++count > node_limit) { return CUTOFF; }
        NStore st(node);
        propagate(st);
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
        const int ra = dfs(a);
        if(ra == SAT || ra == CUTOFF) { return ra; }
        const int rb = dfs(b);
        if(rb == SAT || rb == CUTOFF) { return rb; }
        return (ra == UNKNOWN || rb == UNKNOWN) ? UNKNOWN : UNSAT;
      };
      int ans = dfs(root);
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
    printf("%-36s %8ld %12.3f | %6ld %6ld %8ld %7ld %10ld\n", modes[m].name, empty[m], median(width_ratio[m]),
      answers[m][UNSAT], answers[m][SAT], answers[m][UNKNOWN], answers[m][CUTOFF], nodes[m]);
  }
  printf("(out width: median of the total output width over the one of the interval fixpoint)\n");
  printf("forward propagations changing the input box: %ld\n", inputs_changed);
  printf("unsound: %ld\n", unsound);
  return (unsound != 0 || inputs_changed != 0) ? 1 : 0;
}
