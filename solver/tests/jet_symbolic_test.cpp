// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-jet_symbolic` (design 2, `include/jet_symbolic.hpp`), with the real lala types and
// the CPU path of the directed rounding of cuda-battery.
//
// On random ReLU networks (chains, and DAGs with a residual `Add` layer as in `cersyve`), random
// input boxes and output properties, it compares
//   A. the interval fixpoint alone (affine deduction v2, the residual deduction of JET), and
//   B. the same fixpoint alternated with `symbolic::pass` until a pass changes nothing,
//      with the forms in the slot-major layout (`-jet_sym_layout slot`, the default),
//   C. B with the neuron-major layout (`-jet_sym_layout neuron`),
// and checks that
//   1. A and B contain every sampled solution (soundness),
//   2. B is included in A (B only adds deductions),
//   3. B and C are bitwise identical (the layout only changes the addresses),
// and reports how much tighter B is. It also checks the guards against infinities and NaN:
//   4. on a hand-made network whose forms overflow (an upper bound of +inf, then NaN in the version
//      without the guards), the bounds of B contain the value of the output at a known input;
//   5. `clip_inputs` on random constraints with infinite or NaN coefficients, constants and
//      right-hand sides never cuts off a point of the box that satisfies the constraint.
//
// Tested with cuda-battery v1.5.9, lala-core v1.2.8 and lala-interval main (19d3c0e).
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   g++ -std=c++20 -O1 -frounding-math -Iinclude -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include tests/jet_symbolic_test.cpp -o jet_symbolic_test
//   ./jet_symbolic_test [instances=300] [seed=1]

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "battery/allocator.hpp"
#include "battery/utility.hpp"
#include "lala/vstore.hpp"
#include "lala/interval.hpp"
#include "lala/finterval.hpp"
#include "jet_affine_v2.hpp"
#include "jet_symbolic.hpp"

using namespace lala;
using FItv = Interval<FLB<float, battery::local_memory>>;
using NStore = VStore<FItv, battery::standard_allocator>;
using local_itv = typename FItv::local_type;
using bound_type = typename FItv::LB::value_type;
using LB2 = typename local_itv::LB;
using UB2 = typename local_itv::UB;

// Mirrors of jet::LayerInfo, FastNNReluNetwork and FastProperty (same field names).
struct LayerInfo { int kind, base, size, src0, src1, weight_base, bias_base, has_relu; int sigmoid = 0; int csc_base = 0; };
struct Net {
  int num_neurons = 0, output_layer = 0;
  std::vector<LayerInfo> layers;
  std::vector<float> weights, biases;
  /** The sparse layers (`KIND_SPARSE`): rows, and columns built by `finish_sparse`. */
  std::vector<int> sp_row, sp_col, sp_tcol, sp_trow;
  std::vector<float> sp_val, sp_tval;
  void finish_sparse() { jet::symbolic::build_sparse_columns(layers, sp_row, sp_col, sp_val, sp_tcol, sp_trow, sp_tval); }
  int num_inputs() const { return layers[0].size; }
  int num_layers() const { return (int)layers.size(); }
};
struct NeuronLeq { int x, y; float k; };
struct Prop {
  std::vector<NeuronLeq> leqs;
  int size() const { return (int)leqs.size(); }
};

struct NeuronsAccess {  // same as FastNNRelu::NeuronsAccess
  NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
  bool meet(int i, bound_type l, bound_type u) { return s.embed(i, local_itv(LB2(l), UB2(u))); }
  bool fail(int i) { return s.embed(i, local_itv::bot()); }
};

struct SeqGroup {
  int rank() const { return 0; }
  int size() const { return 1; }
  void sync() const {}
};

static Net make_net(std::mt19937& rng, int n0, int width, int depth, bool residual, int n_out) {
  Net net;
  auto add_layer = [&](int kind, int size, int src0, int src1, bool relu) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      std::normal_distribution<double> nd(0.0, std::sqrt(2.0 / fin)), nb(0.0, 0.1);
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back((float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  add_layer(jet::symbolic::KIND_INPUT, n0, -1, -1, false);
  int prev = add_layer(jet::symbolic::KIND_AFFINE, width, 0, -1, true);
  int skip = prev;
  for(int d = 1; d < depth; ++d) {
    prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, true);
    if(residual && d == 1) { prev = add_layer(jet::symbolic::KIND_ADD, width, prev, skip, (d % 2) == 1); }
  }
  net.output_layer = add_layer(jet::symbolic::KIND_AFFINE, n_out, prev, -1, false);
  return net;
}

static std::vector<double> eval(const Net& net, const std::vector<double>& x) {
  std::vector<double> v(net.num_neurons, 0.0);
  for(int i = 0; i < net.num_inputs(); ++i) { v[i] = x[i]; }
  for(int l = 1; l < net.num_layers(); ++l) {
    const LayerInfo& L = net.layers[l];
    for(int j = 0; j < L.size; ++j) {
      double s;
      if(L.kind == jet::symbolic::KIND_ADD) {
        s = v[net.layers[L.src0].base + j] + v[net.layers[L.src1].base + j];
      }
      else {
        const LayerInfo& S = net.layers[L.src0];
        s = net.biases[L.bias_base + j];
        for(int c = 0; c < S.size; ++c) { s += (double)net.weights[L.weight_base + c * L.size + j] * v[S.base + c]; }
      }
      v[L.base + j] = L.has_relu ? std::max(s, 0.0) : s;
    }
  }
  return v;
}

// --------------------------------------------------------------- interval fixpoint --------
/** `FastNNRelu::deduce_add`, copied verbatim apart from the network accesses. */
static bool deduce_add(const Net& net, NStore& neurons, const LayerInfo& L, int target, int j) {
  using RItv = FInterval<bound_type>;
  const int a_idx = net.layers[L.src0].base + j;
  const int b_idx = net.layers[L.src1].base + j;
  RItv a(neurons[a_idx].lb().value(), neurons[a_idx].ub().value());
  RItv b(neurons[b_idx].lb().value(), neurons[b_idx].ub().value());
  RItv t(neurons[target].lb().value(), neurons[target].ub().value());
  bool has_changed = false;
  if(L.has_relu == 0) {
    tell::fadd(t, a, b);
    has_changed |= neurons.embed(target, local_itv(LB2(t.lb().load()), UB2(t.ub().load())));
  }
  else {
    RItv sum;
    sum.join_top();
    tell::fadd(sum, a, b);
    RItv zero(bound_type{0});
    tell::fmax(t, sum, zero);
    tell::fadd(sum, a, b);
    has_changed |= neurons.embed(target, local_itv(LB2(t.lb().load()), UB2(t.ub().load())));
  }
  has_changed |= neurons.embed(a_idx, local_itv(LB2(a.lb().load()), UB2(a.ub().load())));
  has_changed |= neurons.embed(b_idx, local_itv(LB2(b.lb().load()), UB2(b.ub().load())));
  return has_changed;
}

static bool deduce_leq(NStore& neurons, const NeuronLeq& c) {
  bool ch = neurons.embed(c.x, local_itv(LB2::top(), UB2(battery::add_up<bound_type>(neurons[c.y].ub().value(), c.k))));
  ch |= neurons.embed(c.y, local_itv(LB2(battery::sub_down<bound_type>(neurons[c.x].lb().value(), c.k)), UB2::top()));
  return ch;
}

static void interval_fixpoint(const Net& net, const Prop& prop, NStore& st) {
  bool changed = true;
  while(changed && !st.is_bot()) {
    changed = false;
    for(int l = 1; l < net.num_layers(); ++l) {
      const LayerInfo& L = net.layers[l];
      for(int j = 0; j < L.size; ++j) {
        const int t = L.base + j;
        if(L.kind == jet::symbolic::KIND_ADD) {
          changed |= deduce_add(net, st, L, t, j);
        }
        else {
          NeuronsAccess access{st};
          changed |= jet::affine_v2::deduce<bound_type>(access,
            [&](int c) { return static_cast<bound_type>(net.weights[L.weight_base + c * L.size + j]); },
            net.layers[L.src0].base, net.layers[L.src0].size, t,
            static_cast<bound_type>(net.biases[L.bias_base + j]), L.has_relu != 0);
        }
      }
    }
    for(const NeuronLeq& c : prop.leqs) { changed |= deduce_leq(st, c); }
  }
}

/** The loop of `propagate` with `-jet_symbolic -jet_sym_rounds 0 -jet_sym_layout <layout>`. */
static int symbolic_fixpoint(const Net& net, const Prop& prop, NStore& st, int layout) {
  std::vector<bound_type> forms(jet::symbolic::storage_size(net.num_neurons, net.num_inputs()));
  interval_fixpoint(net, prop, st);
  int rounds = 0;
  SeqGroup g;
  while(!st.is_bot() && rounds < 10000) {
    NeuronsAccess access{st};
    ++rounds;
    if(!jet::symbolic::pass<bound_type>(g, net, prop, access, forms.data(), layout)) { break; }
    interval_fixpoint(net, prop, st);
  }
  return rounds;
}

// ------------------------------------------------------------------ infinities and NaN ----
/** Check 4. x in [-1, 1]:
 *   layer 1 (ReLU): a1 = 1e30 x, a2 = x, d = -x
 *   layer 2 (ReLU): b1 = 1e10 a1 - 1 (its upper bound overflows to +inf), b2 = a2, d2 = d
 *   layer 3 (ReLU): c = -b1 + 4 b2 - 3.5, d3 = d2
 *   layer 4:        o = c + 4 d3,  which is 4 at x = -1.
 * Without the guards, the chord of b1 has the slope inf / inf = NaN, the lower form of c is NaN,
 * c is taken as an active ReLU and keeps the upper form of its pre-activation (negative at x = -1),
 * which gives ub(o) = 0 and cuts x = -1 off the box. */
static bool overflow_network() {
  Net net;
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_INPUT, 0, 1, -1, -1, 0, 0, 0});
  net.num_neurons = 1;
  auto affine = [&](int size, int src, bool relu, std::vector<std::vector<float>> W, std::vector<float> b) {
    net.layers.push_back(LayerInfo{jet::symbolic::KIND_AFFINE, net.num_neurons, size, src, -1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0});
    for(int c = 0; c < net.layers[src].size; ++c) { for(int j = 0; j < size; ++j) { net.weights.push_back(W[j][c]); } }
    for(float v : b) { net.biases.push_back(v); }
    net.num_neurons += size;
  };
  affine(3, 0, true, {{1e30f}, {1}, {-1}}, {0, 0, 0});
  affine(3, 1, true, {{1e10f, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {-1, 0, 0});
  affine(2, 2, true, {{-1, 4, 0}, {0, 0, 1}}, {-3.5f, 0});
  affine(1, 3, false, {{1, 4}}, {0});
  net.output_layer = 4;
  const int o = net.num_neurons - 1;
  const double value = eval(net, {-1.0})[o];
  Prop prop;
  bool ok = true;
  for(int layout : {jet::symbolic::LAYOUT_SLOT, jet::symbolic::LAYOUT_NEURON}) {
    NStore st(AType{0}, net.num_neurons);
    st.embed(0, local_itv(LB2(-1.0f), UB2(1.0f)));
    symbolic_fixpoint(net, prop, st, layout);
    std::fesetround(FE_TONEAREST);
    ok = ok && !st.is_bot() && st[0].lb().value() <= -1.0f && st[o].ub().value() >= value;
    printf("overflowing forms: o = %g at x = -1; bounds: x in [%g, %g], o in [%g, %g]\n", value,
      st[0].lb().value(), st[0].ub().value(), st[o].lb().value(), st[o].ub().value());
  }
  return ok;
}

/** `min_{a in [lo, hi]} a * x`; a NaN coefficient is unknown: any value unless `x = 0`. */
static long double min_term(float lo, float hi, long double x) {
  if(std::isnan(lo) || std::isnan(hi)) { return x == 0 ? 0.0L : -INFINITY; }
  if(x == 0) { return 0; }
  return x > 0 ? (long double)lo * x : (long double)hi * x;
}

/** Check 5. Returns the number of points cut off. */
static long clip_special(int cases, std::mt19937& rng) {
  const float inf = INFINITY, nan = NAN;
  std::uniform_real_distribution<float> u(-2, 2);
  auto special = [&](float v) {
    switch(rng() % 12) { case 0: return -inf; case 1: return inf; case 2: return nan; case 3: return 0.0f; default: return v; }
  };
  long cut = 0, points = 0, clipped = 0;
  for(int t = 0; t < cases; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 1 + (int)(rng() % 5);
    std::vector<float> co(2 * n0);
    for(int k = 0; k < n0; ++k) {
      float a = u(rng), b = u(rng);
      if(a > b) { std::swap(a, b); }
      if(rng() % 5 == 0) { a = b = 0; }
      if(rng() % 3 == 0) { a = special(a); }
      if(rng() % 3 == 0) { b = special(b); }
      if(a > b) { std::swap(a, b); }
      co[k] = a; co[n0 + k] = b;
    }
    const float const_min = (rng() % 4 == 0) ? special(u(rng)) : u(rng);
    const float rhs = (rng() % 4 == 0) ? special(u(rng)) : u(rng);
    NStore st(AType{0}, n0);
    std::vector<float> xl(n0), xu(n0);
    for(int k = 0; k < n0; ++k) {
      xl[k] = u(rng); xu[k] = xl[k] + std::fabs(u(rng));
      if(rng() % 4 == 0) { if(rng() % 2) { xl[k] = 0; } else { xu[k] = 0; } if(xl[k] > xu[k]) { std::swap(xl[k], xu[k]); } }
      if(rng() % 8 == 0) { xu[k] = xl[k]; }
      st.embed(k, local_itv(LB2(xl[k]), UB2(xu[k])));
    }
    NeuronsAccess access{st};
    clipped += jet::symbolic::clip_inputs<float>([&](int k, float& coef_min, float& coef_max) { coef_min = co[k]; coef_max = co[n0 + k]; },
      const_min, rhs, n0, access);
    std::fesetround(FE_TONEAREST);
    const bool meaningful = !std::isnan(const_min) && !std::isnan(rhs);
    for(int s = 0; meaningful && s < 300; ++s) {
      std::vector<long double> x(n0);
      long double lhs = const_min;
      for(int k = 0; k < n0; ++k) {
        const int r = (int)(rng() % 6);
        x[k] = r == 0 ? xl[k] : r == 1 ? xu[k] : (r == 2 && xl[k] <= 0 && xu[k] >= 0) ? 0 : xl[k] + (long double)(xu[k] - xl[k]) * (rng() % 1000) / 999.0L;
        lhs += min_term(co[k], co[n0 + k], x[k]);
      }
      if(std::isnan((double)lhs) || !(lhs <= (long double)rhs)) { continue; }
      ++points;
      bool in = !st.is_bot();
      for(int k = 0; in && k < n0; ++k) { in = x[k] >= st[k].lb().value() && x[k] <= st[k].ub().value(); }
      cut += !in;
    }
  }
  printf("clip_inputs with infinities and NaN: %d constraints (%ld clipped), %ld points satisfying them, %ld cut off\n", cases, clipped, points, cut);
  return cut;
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  long unsound_a = 0, unsound_b = 0, not_included = 0, bot_a = 0, bot_b = 0, rounds = 0, counted = 0;
  long layout_diff = 0;
  double sum_out_ratio = 0, sum_vol_ratio = 0;
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + (int)(rng() % 5);
    const bool residual = (t % 2) == 1;
    Net net = make_net(rng, n0, 10 + (int)(rng() % 30), 2 + (int)(rng() % 2), residual, 2 + (int)(rng() % 3));
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.01, 0.3), u01(0, 1);
    std::vector<double> lo(n0), hi(n0);
    NStore root(AType{0}, net.num_neurons);
    for(int i = 0; i < n0; ++i) {
      const double c = uc(rng), w = uw(rng);
      lo[i] = (float)(c - w); hi[i] = (float)(c + w);
      root.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
    }
    std::vector<std::vector<double>> samples;
    for(int s = 0; s < 3000; ++s) {
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(rng); }
      samples.push_back(eval(net, x));
    }
    const LayerInfo& O = net.layers[net.output_layer];
    const int y0 = O.base, y1 = O.base + 1;
    std::vector<double> ys;
    for(auto& v : samples) { ys.push_back(v[y0]); }
    std::sort(ys.begin(), ys.end());
    const double range = ys.back() - ys.front();
    /** Y0 <= c: at a sampled quantile, or below every sample (often provably empty). */
    const float c0 = (t % 4 == 3) ? (float)(ys.front() - 0.05 * range) : (float)ys[(size_t)(0.3 * (ys.size() - 1))];
    root.embed(y0, local_itv(LB2::top(), UB2(c0)));
    Prop prop;
    if(t % 3 == 0) {
      std::vector<double> d;
      for(auto& v : samples) { d.push_back(v[y0] - v[y1]); }
      std::sort(d.begin(), d.end());
      prop.leqs.push_back(NeuronLeq{y0, y1, (float)d[d.size() / 2]});
    }

    NStore a(root), b(root), c(root);
    interval_fixpoint(net, prop, a);
    const int rounds_b = symbolic_fixpoint(net, prop, b, jet::symbolic::LAYOUT_SLOT);
    const int rounds_c = symbolic_fixpoint(net, prop, c, jet::symbolic::LAYOUT_NEURON);
    rounds += rounds_b;
    std::fesetround(FE_TONEAREST);
    {
      /** Same number of passes, same emptiness, and the same bits for every bound. */
      bool same = rounds_b == rounds_c && b.is_bot() == c.is_bot();
      for(int i = 0; same && !b.is_bot() && i < net.num_neurons; ++i) {
        const bound_type bl = b[i].lb().value(), cl = c[i].lb().value();
        const bound_type bu = b[i].ub().value(), cu = c[i].ub().value();
        same = std::memcmp(&bl, &cl, sizeof(bound_type)) == 0 && std::memcmp(&bu, &cu, sizeof(bound_type)) == 0;
      }
      layout_diff += !same;
    }

    for(auto* st : {&a, &b}) {
      long bad = 0;
      for(auto& v : samples) {
        bool sol = v[y0] <= (double)c0;
        for(const NeuronLeq& c : prop.leqs) { sol = sol && (v[c.x] - v[c.y] <= (double)c.k); }
        if(!sol) { continue; }
        if(st->is_bot()) { ++bad; continue; }
        for(int i = 0; i < net.num_neurons; ++i) {
          const double tol = 1e-9 * std::max(1.0, std::fabs(v[i]));
          if(v[i] < (*st)[i].lb().value() - tol || v[i] > (*st)[i].ub().value() + tol) { ++bad; break; }
        }
      }
      (st == &a ? unsound_a : unsound_b) += bad;
    }
    bot_a += a.is_bot();
    bot_b += b.is_bot();
    if(a.is_bot() && !b.is_bot()) { ++not_included; }
    if(!a.is_bot() && !b.is_bot()) {
      for(int i = 0; i < net.num_neurons; ++i) {
        if(b[i].lb().value() < a[i].lb().value() || b[i].ub().value() > a[i].ub().value()) { ++not_included; break; }
      }
      double wa = 0, wb = 0, va = 1, vb = 1;
      for(int i = O.base; i < O.base + O.size; ++i) {
        wa += a[i].ub().value() - a[i].lb().value();
        wb += b[i].ub().value() - b[i].lb().value();
      }
      for(int i = 0; i < n0; ++i) {
        va *= a[i].ub().value() - a[i].lb().value();
        vb *= b[i].ub().value() - b[i].lb().value();
      }
      sum_out_ratio += wb / wa;
      sum_vol_ratio += vb / va;
      ++counted;
    }
  }
  printf("instances: %d\n", instances);
  printf("unsound samples: interval = %ld, interval + symbolic = %ld\n", unsound_a, unsound_b);
  printf("instances where the symbolic result is not included in the interval one: %ld\n", not_included);
  printf("proven empty: interval = %ld, interval + symbolic = %ld\n", bot_a, bot_b);
  printf("on the %ld instances non-empty for both: mean output width ratio = %.3f, mean input volume ratio = %.3f\n",
    counted, sum_out_ratio / std::max(1L, counted), sum_vol_ratio / std::max(1L, counted));
  printf("symbolic passes: %.2f per instance\n", (double)rounds / instances);
  printf("instances where the two layouts differ (bitwise): %ld\n", layout_diff);
  const bool overflow_ok = overflow_network();
  const long cut = clip_special(10 * instances, rng);
  return (unsound_a == 0 && unsound_b == 0 && not_included == 0 && layout_diff == 0 && overflow_ok && cut == 0) ? 0 : 1;
}
