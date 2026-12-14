// Copyright 2026 Yi-Nung Tsao
//
// Host test of the backward contractor of `-jet_backward` (`include/jet_backward.hpp`).
//
//   A. Soundness. Random networks with the layers of JET: affine, a scale of the inputs (cora_2024),
//      scales with an activation, residual additions, ReLU and sigmoid activations, zero weights and
//      biases that make ReLUs inactive. A random box, and a counterexample region: a comparison
//      `Y_a - Y_b <= k` and a bound of an output, with `k` and the bound at a random distance (both
//      signs) of their value at a random point of the box. The store is the interval fixpoint of the
//      region (`interval_fixpoint` of `search_replay_common.hpp`), then rounds of the backward pass
//      alternated with the interval fixpoint, with every combination of the options (`neurons`,
//      `spec`, `clip`, `et`, `reuse`, the root bounds of a previous node, the number of rows per group). Points of
//      the box (random, and around the point that defines the region) are evaluated in `long double`:
//      every point of the region (with a margin) must be in the final store (the inputs and every
//      neuron), and the store must not be empty if there is one.
//   B. Precision. On chains of ReLU layers, one pass (`neurons`, `spec`, no clipping) from the
//      interval bounds of the box (no property) is compared with CROWN computed in `long double` by
//      this file (the same algorithm: the unstable neurons layer by layer, the best bound over the
//      depths, the adaptive lower relaxation): the bounds of the outputs must be at most the
//      reference (they are rounded outward) and within a small tolerance of it.
//   C. Determinism. The pass with 1, 3 and 8 threads (`std::thread`, a barrier as `sync`) gives the
//      same store, bit for bit.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O2 -frounding-math -pthread -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/jet_backward_test.cpp -o jet_backward_test
//   ./jet_backward_test [instances=300] [seed=1]

#include "search_replay_common.hpp"
#include "jet_backward.hpp"
#include <barrier>
#include <thread>
#include <functional>

using LD = long double;
using Scr = jet::backward::Scratch<bound_type>;

static Net make_test_net(std::mt19937& rng, int n0, int width, int depth, bool input_scale, bool hidden_scale,
  bool residual, double sigmoid_rate, int n_out, double zero_weights, double bias_shift)
{
  Net net;
  std::normal_distribution<double> nb(0.0, 0.3);
  std::uniform_real_distribution<double> u01(0, 1), us(0.2, 3.0);
  auto add_layer = [&](int kind, int size, int src0, int src1, int act) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), act == 1 ? 1 : 0};
    L.sigmoid = act == 2 ? 1 : 0;
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      std::normal_distribution<double> nd(0.0, std::sqrt(2.0 / fin));
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back(u01(rng) < zero_weights ? 0.0f : (float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)(nb(rng) - (u01(rng) < 0.3 ? bias_shift : 0.0))); }
    }
    else if(kind == jet::symbolic::KIND_SCALE) {
      for(int j = 0; j < size; ++j) {
        const double s = u01(rng) < 0.1 ? 0.0 : us(rng) * (u01(rng) < 0.3 ? -1.0 : 1.0);
        net.weights.push_back((float)s);
        net.biases.push_back((float)nb(rng));
      }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  auto act = [&]() { return u01(rng) < sigmoid_rate ? 2 : 1; };
  add_layer(jet::symbolic::KIND_INPUT, n0, -1, -1, 0);
  int prev = 0;
  if(input_scale) { prev = add_layer(jet::symbolic::KIND_SCALE, n0, 0, -1, 0); }
  prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, act());
  const int skip = prev;
  if(hidden_scale) { prev = add_layer(jet::symbolic::KIND_SCALE, width, prev, -1, act()); }
  for(int d = 1; d < depth; ++d) {
    prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, act());
    if(residual && d == 1) { prev = add_layer(jet::symbolic::KIND_ADD, width, prev, skip, act()); }
  }
  net.output_layer = add_layer(jet::symbolic::KIND_AFFINE, n_out, prev, -1, 0);
  return net;
}

static std::vector<LD> eval_ld(const Net& net, const std::vector<LD>& x) {
  std::vector<LD> v(net.num_neurons, 0.0L);
  for(int i = 0; i < net.num_inputs(); ++i) { v[i] = x[i]; }
  for(int l = 1; l < net.num_layers(); ++l) {
    const LayerInfo& L = net.layers[l];
    for(int j = 0; j < L.size; ++j) {
      LD s;
      if(L.kind == jet::symbolic::KIND_ADD) { s = v[net.layers[L.src0].base + j] + v[net.layers[L.src1].base + j]; }
      else if(L.kind == jet::symbolic::KIND_SCALE) { s = (LD)net.weights[L.weight_base + j] * v[net.layers[L.src0].base + j] + (LD)net.biases[L.bias_base + j]; }
      else {
        const LayerInfo& S = net.layers[L.src0];
        s = net.biases[L.bias_base + j];
        for(int c = 0; c < S.size; ++c) { s += (LD)net.weights[L.weight_base + c * L.size + j] * v[S.base + c]; }
      }
      v[L.base + j] = L.has_relu ? (s > 0 ? s : 0.0L) : (L.sigmoid ? (s >= 0 ? 1.0L / (1.0L + expl(-s)) : expl(s) / (1.0L + expl(s))) : s);
    }
  }
  return v;
}

/** The scratch of one pass, owned. */
struct ScratchStore {
  std::vector<bound_type> values;
  std::vector<int> ints;
  Scr s;
  ScratchStore(const Net& net, int rows) {
    int wmax = 0;
    for(const auto& L : net.layers) { wmax = std::max(wmax, L.size); }
    const int R = jet::backward::rows_per_group(rows);
    values.assign(jet::backward::scratch_values(net.num_neurons, R), bound_type{0});
    ints.assign(jet::backward::scratch_ints(net.num_layers(), wmax, R), 0);
    s = jet::backward::make_scratch<bound_type>(values.data(), ints.data(), net.num_neurons, net.num_layers(), wmax, R);
  }
};

/** A group of `n` host threads, `sync` a barrier. */
struct ThreadGroup {
  int r, n;
  std::barrier<>* b;
  int rank() const { return r; }
  int size() const { return n; }
  void sync() const { b->arrive_and_wait(); }
};

static bool run_pass(int threads, const Net& net, const Prop& prop, NStore& st, ScratchStore& sc,
  const bound_type* root_p, const jet::backward::Options& o)
{
  if(threads <= 1) {
    SeqGroup g;
    NeuronsAccess a{st};
    return jet::backward::pass<bound_type>(g, net, prop, a, sc.s, root_p, o);
  }
  std::barrier<> bar(threads);
  std::vector<int> res(threads, 0);
  std::vector<std::thread> pool;
  for(int t = 0; t < threads; ++t) {
    pool.emplace_back([&, t]() {
      std::fesetround(FE_TONEAREST);
      ThreadGroup g{t, threads, &bar};
      NeuronsAccess a{st};
      res[t] = jet::backward::pass<bound_type>(g, net, prop, a, sc.s, root_p, o) ? 1 : 0;
    });
  }
  for(auto& th : pool) { th.join(); }
  for(int t = 1; t < threads; ++t) { if(res[t] != res[0]) { printf("  threads disagree on the return value\n"); } }
  return res[0] != 0;
}

// ------------------------------------------------------------------ B. reference CROWN (chains) ---
struct RefBounds { std::vector<LD> pl, pu, yl, yu; };

/** CROWN in `long double` on a chain of affine layers (ReLU except the output), as `pass` with `neurons`
 * and `spec`, no clipping, from the interval bounds of the box. Returns the bounds of the outputs. */
static void ref_crown(const Net& net, const std::vector<LD>& lo, const std::vector<LD>& hi, std::vector<LD>& out_lb, std::vector<LD>& out_ub) {
  const int N = net.num_neurons, n0 = net.num_inputs();
  RefBounds B{std::vector<LD>(N), std::vector<LD>(N), std::vector<LD>(N), std::vector<LD>(N)};
  for(int k = 0; k < n0; ++k) { B.yl[k] = lo[k]; B.yu[k] = hi[k]; }
  auto W = [&](int l, int c, int j) { const auto& L = net.layers[l]; return (LD)net.weights[L.weight_base + c * L.size + j]; };
  /** IBP. */
  for(int l = 1; l < net.num_layers(); ++l) {
    const auto& L = net.layers[l]; const auto& S = net.layers[L.src0];
    for(int j = 0; j < L.size; ++j) {
      LD a = net.biases[L.bias_base + j], b = a;
      for(int c = 0; c < S.size; ++c) {
        const LD w = W(l, c, j);
        a += w >= 0 ? w * B.yl[S.base + c] : w * B.yu[S.base + c];
        b += w >= 0 ? w * B.yu[S.base + c] : w * B.yl[S.base + c];
      }
      const int i = L.base + j;
      B.pl[i] = a; B.pu[i] = b;
      B.yl[i] = L.has_relu ? std::max(a, 0.0L) : a;
      B.yu[i] = L.has_relu ? std::max(b, 0.0L) : b;
    }
  }
  /** The lower bound of `A . p_l` (A over the layer l), best over the depths. */
  auto backsub = [&](int l, std::vector<LD> A) {
    LD best = -INFINITY, c = 0;
    for(int k = l; k >= 1; --k) {
      const auto& L = net.layers[k]; const auto& S = net.layers[L.src0];
      if(k != l && L.has_relu) {
        for(int j = 0; j < L.size; ++j) {
          const int i = L.base + j; const LD q = A[j], pl = B.pl[i], pu = B.pu[i];
          if(q == 0) { continue; }
          if(pu <= 0) { A[j] = 0; }
          else if(pl >= 0) { }
          else if(q > 0) { A[j] = (pu > -pl) ? q : 0; }
          else { const LD s = pu / (pu - pl); A[j] = q * s; c += q * s * (-pl); }
        }
      }
      for(int j = 0; j < L.size; ++j) { c += A[j] * (LD)net.biases[L.bias_base + j]; }
      std::vector<LD> A2(S.size, 0.0L);
      for(int cc = 0; cc < S.size; ++cc) { for(int j = 0; j < L.size; ++j) { A2[cc] += W(k, cc, j) * A[j]; } }
      A = A2;
      LD v = c;
      for(int cc = 0; cc < S.size; ++cc) { v += A[cc] >= 0 ? A[cc] * B.yl[S.base + cc] : A[cc] * B.yu[S.base + cc]; }
      best = std::max(best, v);
    }
    return best;
  };
  for(int l = 1; l < net.num_layers(); ++l) {
    const auto& L = net.layers[l];
    if(l == net.output_layer) { continue; }
    std::vector<std::pair<int, std::pair<LD, LD>>> upd;
    for(int j = 0; j < L.size; ++j) {
      const int i = L.base + j;
      if(!(B.pl[i] < 0 && B.pu[i] > 0)) { continue; }
      std::vector<LD> A(L.size, 0.0L);
      A[j] = 1; const LD lb = backsub(l, A);
      A[j] = -1; const LD ub = -backsub(l, A);
      upd.push_back({i, {lb, ub}});
    }
    for(auto& u : upd) {
      const int i = u.first;
      B.pl[i] = std::max(B.pl[i], u.second.first); B.pu[i] = std::min(B.pu[i], u.second.second);
      B.yl[i] = std::max(B.pl[i], 0.0L); B.yu[i] = std::max(B.pu[i], 0.0L);
    }
  }
  const auto& O = net.layers[net.output_layer];
  out_lb.assign(O.size, 0); out_ub.assign(O.size, 0);
  for(int j = 0; j < O.size; ++j) {
    std::vector<LD> A(O.size, 0.0L);
    A[j] = 1; out_lb[j] = std::max(B.pl[O.base + j], backsub(net.output_layer, A));
    A[j] = -1; out_ub[j] = std::min(B.pu[O.base + j], -backsub(net.output_layer, A));
  }
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 gen(seed);
  std::uniform_real_distribution<double> u01(0, 1);
  long violations = 0, region_points = 0, proved_empty = 0, false_empty = 0, runs = 0, determinism = 0;
  long tighter_than_store = 0, input_clipped = 0, empty_by_backward = 0;
  const double deltas[] = {-0.5, -0.05, -0.002, 0.0, 0.002, 0.05, 0.5};
  // ------------------------------------------------------------------ A and C ---
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + gen() % 5;
    const int width = 3 + gen() % 8;
    const int depth = 1 + gen() % 4;
    const int n_out = 2 + gen() % 3;
    const double sig = (t % 3 == 2) ? 0.5 : 0.0;
    Net net = make_test_net(gen, n0, width, depth, t % 4 == 1, t % 5 == 2, t % 3 == 1, sig, n_out, (t % 6 == 0) ? 0.3 : 0.0, (t % 7 == 3) ? 1.0 : 0.0);
    if(t % 5 == 4) { for(float& w : net.weights) { w *= 2.5f; } }  // wide intervals, many unstable ReLUs
    const auto& O = net.layers[net.output_layer];
    std::vector<double> lo(n0), hi(n0);
    for(int k = 0; k < n0; ++k) {
      const double c = (u01(gen) - 0.5) * 2, r = 0.02 + u01(gen) * (t % 2 ? 0.8 : 0.2);
      lo[k] = (float)(c - r); hi[k] = (float)(c + r);
    }
    std::vector<LD> x0(n0);
    for(int k = 0; k < n0; ++k) { x0[k] = lo[k] + (hi[k] - lo[k]) * u01(gen); }
    const auto v0 = eval_ld(net, x0);
    const int a = O.base + gen() % O.size;
    int b = O.base + gen() % O.size;
    if(b == a) { b = O.base + (b - O.base + 1) % O.size; }
    const int c_out = O.base + gen() % O.size;
    const double d1 = deltas[gen() % 7], d2 = deltas[gen() % 7];
    Prop prop;
    const LD diff0 = v0[a] - v0[b];
    prop.leqs.push_back({a, b, (float)(diff0 + d1 * (1 + std::fabs((double)diff0)))});
    const float out_ub = (float)(v0[c_out] + d2 * (1 + std::fabs((double)v0[c_out])));
    /** The points of the test, and which ones are in the region (with a margin). */
    std::vector<std::vector<LD>> pts;
    for(int s = 0; s < 600; ++s) {
      std::vector<LD> x(n0);
      for(int k = 0; k < n0; ++k) {
        if(s % 2 == 0) { x[k] = lo[k] + (hi[k] - lo[k]) * u01(gen); }
        else {
          std::normal_distribution<double> nd(0.0, 0.05 * (hi[k] - lo[k]));
          x[k] = std::min<LD>(hi[k], std::max<LD>(lo[k], x0[k] + nd(gen)));
        }
      }
      pts.push_back(x);
    }
    pts.push_back(x0);
    std::vector<std::vector<LD>> vals;
    std::vector<char> inside;
    for(const auto& x : pts) {
      const auto v = eval_ld(net, x);
      const LD m = 1e-7L;
      const bool in = (v[a] - v[b] <= (LD)prop.leqs[0].k - m * (1 + fabsl(v[a] - v[b]))) && (v[c_out] <= (LD)out_ub - m * (1 + fabsl(v[c_out])));
      vals.push_back(v); inside.push_back(in ? 1 : 0);
    }
    const int R0 = 2 + 2 * (gen() % 6);
    for(int variant = 0; variant < 8; ++variant) {
      jet::backward::Options o;
      o.neurons = variant != 3;
      o.spec = variant != 4;
      o.clip = variant % 2 == 1;
      o.et = variant == 5 || variant == 7;
      o.rows = (variant == 6) ? 1 : R0 + (variant == 2 ? 1 : 0);  // odd and too small requests are fixed by rows_per_group
      std::fesetround(FE_TONEAREST);
      NStore st(AType{0}, net.num_neurons);
      for(int k = 0; k < n0; ++k) { st.embed(k, local_itv(LB2((float)lo[k]), UB2((float)hi[k]))); }
      st.embed(c_out, local_itv(LB2::top(), UB2(out_ub)));
      interval_fixpoint(net, prop, st);
      std::fesetround(FE_TONEAREST);
      /** The root of a previous node: the same box without the property, one pass, its bounds of p. */
      std::vector<bound_type> root_p;
      if(variant == 7) {
        NStore root(AType{0}, net.num_neurons);
        for(int k = 0; k < n0; ++k) { root.embed(k, local_itv(LB2((float)lo[k]), UB2((float)hi[k]))); }
        interval_fixpoint(net, Prop{}, root);
        ScratchStore rs(net, R0);
        jet::backward::Options ro; ro.rows = R0;
        run_pass(1, net, Prop{}, root, rs, nullptr, ro);
        root_p.assign(2 * net.num_neurons, 0);
        for(int i = 0; i < net.num_neurons; ++i) { root_p[i] = rs.s.p_lb[i]; root_p[net.num_neurons + i] = rs.s.p_ub[i]; }
      }
      const NStore before = st;
      ScratchStore sc(net, o.rows);
      for(int round = 0; round < 3 && !st.is_bot(); ++round) {
        o.reuse = round > 0;
        const bool ch = run_pass(1, net, prop, st, sc, root_p.empty() ? nullptr : root_p.data(), o);
        std::fesetround(FE_TONEAREST);
        if(!ch) { break; }
        interval_fixpoint(net, prop, st);
        std::fesetround(FE_TONEAREST);
      }
      ++runs;
      if(!st.is_bot()) {
        for(int i = 0; i < net.num_neurons; ++i) {
          if(st[i].lb().value() > before[i].lb().value() || st[i].ub().value() < before[i].ub().value()) { ++tighter_than_store; break; }
        }
        for(int k = 0; k < n0; ++k) {
          if(st[k].lb().value() > before[k].lb().value() || st[k].ub().value() < before[k].ub().value()) { ++input_clipped; break; }
        }
      }
      bool any_inside = false;
      for(size_t p = 0; p < pts.size(); ++p) {
        if(!inside[p]) { continue; }
        any_inside = true;
        ++region_points;
        if(st.is_bot()) { continue; }
        for(int i = 0; i < net.num_neurons; ++i) {
          const LD v = vals[p][i];
          const LD tol = 1e-9L * (1 + fabsl(v));
          if(v < (LD)st[i].lb().value() - tol || v > (LD)st[i].ub().value() + tol) {
            if(violations < 10) {
              printf("  VIOLATION instance %d variant %d: neuron %d value %.12Lg not in [%.12g, %.12g]\n", t, variant, i, v,
                (double)st[i].lb().value(), (double)st[i].ub().value());
            }
            ++violations;
            break;
          }
        }
      }
      if(st.is_bot()) {
        ++proved_empty;
        if(!before.is_bot()) { ++empty_by_backward; }
        if(any_inside) {
          if(false_empty < 10) { printf("  FALSE EMPTY instance %d variant %d\n", t, variant); }
          ++false_empty;
        }
      }
      /** C. Determinism with several threads (one pass from the same store). */
      if(variant == 1 || variant == 5 || variant == 7) {
        NStore s1 = before, s3 = before, s8 = before;
        ScratchStore c1(net, o.rows), c3(net, o.rows), c8(net, o.rows);
        o.reuse = false;
        const bound_type* rp = root_p.empty() ? nullptr : root_p.data();
        run_pass(1, net, prop, s1, c1, rp, o);
        run_pass(3, net, prop, s3, c3, rp, o);
        run_pass(8, net, prop, s8, c8, rp, o);
        std::fesetround(FE_TONEAREST);
        bool same = s1.is_bot() == s3.is_bot() && s1.is_bot() == s8.is_bot();
        for(int i = 0; same && !s1.is_bot() && i < net.num_neurons; ++i) {
          same = s1[i].lb().value() == s3[i].lb().value() && s1[i].ub().value() == s3[i].ub().value()
              && s1[i].lb().value() == s8[i].lb().value() && s1[i].ub().value() == s8[i].ub().value();
        }
        if(!same) {
          if(determinism < 5) { printf("  NOT DETERMINISTIC instance %d variant %d\n", t, variant); }
          ++determinism;
        }
      }
    }
  }
  printf("A. runs %ld: points of the region %ld, violations %ld; stores proved empty %ld (%ld by the backward rounds), of which with a point of the region %ld; store tightened in %ld runs, inputs clipped in %ld\n",
    runs, region_points, violations, proved_empty, empty_by_backward, false_empty, tighter_than_store, input_clipped);
  printf("C. multi-threaded passes that differ: %ld\n", determinism);
  // ------------------------------------------------------------------ B ---
  long compared = 0, looser = 0, too_tight = 0;
  LD max_gap = 0;
  for(int t = 0; t < instances / 2; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + gen() % 5;
    Net net = make_test_net(gen, n0, 4 + gen() % 10, 2 + gen() % 4, false, false, false, 0.0, 2 + gen() % 3, 0.0, 0.0);
    if(t % 2) { for(float& w : net.weights) { w *= 2.0f; } }
    std::vector<LD> lo(n0), hi(n0);
    NStore st(AType{0}, net.num_neurons);
    for(int k = 0; k < n0; ++k) {
      const double c = (u01(gen) - 0.5) * 2, r = 0.05 + u01(gen) * 0.5;
      lo[k] = (float)(c - r); hi[k] = (float)(c + r);
      st.embed(k, local_itv(LB2((float)lo[k]), UB2((float)hi[k])));
    }
    interval_fixpoint(net, Prop{}, st, true);
    std::fesetround(FE_TONEAREST);
    jet::backward::Options o;
    o.rows = 2 + 2 * (gen() % 8);
    ScratchStore sc(net, o.rows);
    run_pass(1, net, Prop{}, st, sc, nullptr, o);
    std::fesetround(FE_TONEAREST);
    std::vector<LD> rl, ru;
    ref_crown(net, lo, hi, rl, ru);
    const auto& O = net.layers[net.output_layer];
    for(int j = 0; j < O.size; ++j) {
      const LD jl = st[O.base + j].lb().value(), ju = st[O.base + j].ub().value();
      const LD tol = 1e-3L * (1 + fabsl(rl[j])), tol2 = 1e-3L * (1 + fabsl(ru[j]));
      ++compared;
      if(jl > rl[j] + 1e-5L * (1 + fabsl(rl[j])) || ju < ru[j] - 1e-5L * (1 + fabsl(ru[j]))) {
        if(too_tight < 5) { printf("  TIGHTER THAN THE REFERENCE instance %d output %d: [%.9Lg, %.9Lg] vs [%.9Lg, %.9Lg]\n", t, j, jl, ju, rl[j], ru[j]); }
        ++too_tight;
      }
      if(rl[j] - jl > tol || ju - ru[j] > tol2) {
        if(looser < 5) { printf("  LOOSER THAN THE REFERENCE instance %d output %d: [%.9Lg, %.9Lg] vs [%.9Lg, %.9Lg]\n", t, j, jl, ju, rl[j], ru[j]); }
        ++looser;
      }
      max_gap = std::max(max_gap, std::max((rl[j] - jl) / (1 + fabsl(rl[j])), (ju - ru[j]) / (1 + fabsl(ru[j]))));
    }
  }
  printf("B. outputs compared with CROWN in long double: %ld, looser beyond 1e-3: %ld, tighter beyond 1e-5: %ld, largest relative gap %.3Lg\n",
    compared, looser, too_tight, max_gap);
  const bool ok = violations == 0 && false_empty == 0 && determinism == 0 && looser == 0 && too_tight == 0;
  printf("%s\n", ok ? "OK" : "FAILED");
  return ok ? 0 : 1;
}
