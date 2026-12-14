// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-jet_affine v2` against the original JET deduction (v1), with the real lala types
// and the CPU path of the directed rounding of cuda-battery.
//
// v1 below is the body of `FastNNRelu::deduce_neuron` (affine case) copied verbatim, only with the
// network fields passed as arguments; v2 is `jet::affine_v2::deduce` itself, through the same
// adapter as `FastNNRelu::NeuronsAccess`.
//
// It checks, on random ReLU networks, input boxes and output properties:
//   1. both versions reach a fixpoint that contains every sampled solution (soundness);
//   2. the two fixpoints are equal, or report the largest difference in ulps;
//   3. how many backward meets v2 still performs.
//
// Tested with cuda-battery v1.5.9, lala-core v1.2.8 and lala-interval main (19d3c0e); lala-interval
// main needs `battery::midpoint`, which v1.5.8 of cuda-battery does not have.
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   g++ -std=c++20 -O1 -frounding-math -Iinclude -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include tests/jet_affine_v2_test.cpp -o jet_affine_v2_test
//   ./jet_affine_v2_test [instances=200] [seed=1]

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

using namespace lala;
using FItv = Interval<FLB<float, battery::local_memory>>;
using NStore = VStore<FItv, battery::standard_allocator>;
using local_itv = typename FItv::local_type;
using bound_type = typename FItv::LB::value_type;
using LB2 = typename local_itv::LB;
using UB2 = typename local_itv::UB;

struct Layer {
  int base, size, src_base, src_size;
  bool relu;
  std::vector<float> W;  // column-major: W[c * size + j]
  std::vector<float> b;
};

struct Net {
  int n_inputs = 0, num_neurons = 0;
  std::vector<Layer> layers;
};

static Net make_net(std::mt19937& rng, const std::vector<int>& sizes) {
  Net net;
  net.n_inputs = sizes[0];
  int base = sizes[0];
  for(size_t k = 1; k < sizes.size(); ++k) {
    Layer L;
    L.base = base; L.size = sizes[k]; L.src_base = base - sizes[k - 1]; L.src_size = sizes[k - 1];
    L.relu = (k + 1 < sizes.size());
    std::normal_distribution<double> nd(0.0, std::sqrt(2.0 / L.src_size));
    std::normal_distribution<double> nb(0.0, 0.1);
    L.W.resize(L.src_size * L.size);
    for(auto& w : L.W) { w = (float)nd(rng); }
    for(int j = 0; j < L.size; ++j) { L.b.push_back((float)nb(rng)); }
    if(k == 1) { L.W[0] = 0.0f; }  // exercise zero weights
    net.layers.push_back(L);
    base += sizes[k];
  }
  net.num_neurons = base;
  return net;
}

// ---------------------------------------------------------------- v1 (verbatim) ----------
static bool deduce_v1(NStore& neurons, const Layer& L, int target) {
  const int j = target - L.base;
  using RItv = FInterval<bound_type>;
  const int layer_size = L.size;
  const int prev_base = L.src_base;
  const int fan_in = L.src_size;
  const auto& weights = L.W;
  const int wbase = j;
  RItv sum(bound_type(0));
  RItv r1, r2, r3;
  for(int c = 0; c < fan_in; ++c) {
    r1 = RItv(neurons[prev_base + c].lb().value(), neurons[prev_base + c].ub().value());
    r2 = RItv(static_cast<bound_type>(weights[wbase + c * layer_size]));
    r3.join_top();
    r3.mul(r1, r2);
    if(r3.is_bot()) { sum.meet_bot(); break; }
    sum.lb() = battery::add_down<bound_type>(sum.lb().load(), r3.lb().load());
    sum.ub() = battery::add_up<bound_type>(sum.ub().load(), r3.ub().load());
  }
  if(sum.is_bot()) {
    return neurons.embed(target, local_itv::bot());
  }
  r1 = RItv(static_cast<bound_type>(L.b[j]));
  r2.join_top();
  r2.add(sum, r1);
  const bool apply_relu = L.relu;
  RItv zero(bound_type{0});
  r3 = RItv(neurons[target].lb().value(), neurons[target].ub().value());
  if(apply_relu) {
    tell::fmax(r3, r2, zero);
  }
  else {
    r3.meet(r2);
    r2 = r3;
  }
  bool has_changed = neurons.embed(target,
    local_itv(typename local_itv::LB(r3.lb().load()), typename local_itv::UB(r3.ub().load())));
  RItv nsum;
  nsum.sub(r2, r1);
  if(!nsum.is_bot()) {
    RItv partial;
    for(int c = 0; c < fan_in; ++c) {
      r1 = RItv(neurons[prev_base + c].lb().value(), neurons[prev_base + c].ub().value());
      r2 = RItv(static_cast<bound_type>(weights[wbase + c * layer_size]));
      r3.join_top();
      r3.mul(r1, r2);
      partial.lb() = battery::sub_down<bound_type>(sum.lb().load(), r3.lb().load());
      partial.ub() = battery::sub_up<bound_type>(sum.ub().load(), r3.ub().load());
      tell::fadd(nsum, partial, r3);
      tell::fmul(r3, r1, r2);
      has_changed |= neurons.embed(prev_base + c,
        local_itv(typename local_itv::LB(r1.lb().load()), typename local_itv::UB(r1.ub().load())));
    }
  }
  return has_changed;
}

// ------------------------------------------------------------------------- v2 -------------
static long g_backward_meets = 0;

struct NeuronsAccess {  // same as FastNNRelu::NeuronsAccess
  NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
  bool meet(int i, bound_type l, bound_type u) {
    return s.embed(i, local_itv(typename local_itv::LB(l), typename local_itv::UB(u)));
  }
  bool fail(int i) { return s.embed(i, local_itv::bot()); }
};

struct CountingAccess : NeuronsAccess {
  int target;
  bool meet(int i, bound_type l, bound_type u) {
    if(i != target) { ++g_backward_meets; }
    return NeuronsAccess::meet(i, l, u);
  }
};

static bool deduce_v2(NStore& neurons, const Layer& L, int target) {
  const int j = target - L.base;
  CountingAccess access{{neurons}, target};
  return jet::affine_v2::deduce<bound_type>(access,
    [&](int c) { return static_cast<bound_type>(L.W[j + c * L.size]); },
    L.src_base, L.src_size, target, static_cast<bound_type>(L.b[j]), L.relu);
}

// --------------------------------------------------------------------- driver -------------
struct Leq { int x, y; float k; };  // neurons[x] - neurons[y] <= k, as FastNNRelu::deduce_property

static bool deduce_leq(NStore& neurons, const Leq& c) {
  bool ch = neurons.embed(c.x, local_itv(LB2::top(),
    typename local_itv::UB(battery::add_up<bound_type>(neurons[c.y].ub().value(), c.k))));
  ch |= neurons.embed(c.y, local_itv(typename local_itv::LB(battery::sub_down<bound_type>(neurons[c.x].lb().value(), c.k)),
    UB2::top()));
  return ch;
}

template <class Deduce>
static int fixpoint(const Net& net, NStore& st, const std::vector<Leq>& leqs, Deduce deduce) {
  int it = 0;
  bool changed = true;
  while(changed && !st.is_bot() && it < 100000) {
    changed = false;
    ++it;
    for(const Layer& L : net.layers) {
      for(int j = 0; j < L.size; ++j) { changed |= deduce(st, L, L.base + j); }
    }
    for(const Leq& c : leqs) { changed |= deduce_leq(st, c); }
  }
  return it;
}

static std::vector<double> eval(const Net& net, const std::vector<double>& x) {
  std::vector<double> v(x);
  v.resize(net.num_neurons);
  for(const Layer& L : net.layers) {
    for(int j = 0; j < L.size; ++j) {
      double s = L.b[j];
      for(int c = 0; c < L.src_size; ++c) { s += (double)L.W[c * L.size + j] * v[L.src_base + c]; }
      v[L.base + j] = L.relu ? std::max(s, 0.0) : s;
    }
  }
  return v;
}

static long ulp_diff(float a, float b) {
  if(a == b) { return 0; }
  if(!std::isfinite(a) || !std::isfinite(b)) { return -1; }
  int32_t ia, ib; std::memcpy(&ia, &a, 4); std::memcpy(&ib, &b, 4);
  if(ia < 0) { ia = INT32_MIN - ia; }
  if(ib < 0) { ib = INT32_MIN - ib; }
  return std::labs((long)ia - (long)ib);
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 200;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  const std::vector<std::vector<int>> shapes = {{5, 50, 50, 5}, {5, 30, 30, 30, 5}, {3, 8, 8, 2}};
  long unsound_v1 = 0, unsound_v2 = 0, equal = 0, max_ulp = 0, inf_diff = 0, bots = 0;
  long iters_v1 = 0, iters_v2 = 0, tighter_v1 = 0, tighter_v2 = 0;
  for(int t = 0; t < instances; ++t) {
    const auto& sizes = shapes[t % shapes.size()];
    Net net = make_net(rng, sizes);
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.002, 0.3);
    NStore root(AType{0}, net.num_neurons);
    std::vector<double> lo(net.n_inputs), hi(net.n_inputs);
    for(int i = 0; i < net.n_inputs; ++i) {
      std::fesetround(FE_TONEAREST);
      const double c = uc(rng), w = uw(rng);
      lo[i] = (float)(c - w); hi[i] = (float)(c + w);
      root.embed(i, local_itv(typename local_itv::LB((float)lo[i]), typename local_itv::UB((float)hi[i])));
    }
    // A property made active on purpose: Y0 <= q-quantile of the sampled Y0, and Y0 - Y1 <= k.
    std::fesetround(FE_TONEAREST);
    std::vector<std::vector<double>> samples;
    std::uniform_real_distribution<double> u01(0, 1);
    for(int s = 0; s < 3000; ++s) {
      std::vector<double> x(net.n_inputs);
      for(int i = 0; i < net.n_inputs; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(rng); }
      samples.push_back(eval(net, x));
    }
    const int y0 = net.num_neurons - sizes.back(), y1 = y0 + 1;
    std::vector<double> ys;
    for(auto& v : samples) { ys.push_back(v[y0]); }
    std::sort(ys.begin(), ys.end());
    const double q = (t % 3 == 0) ? 0.0 : (t % 3 == 1 ? 0.3 : 0.9);
    /** One instance in five gets a property below every sampled value (often provably empty). */
    const float c0 = (t % 5 == 4) ? (float)(ys.front() - 0.5 * (ys.back() - ys.front()))
                                  : (float)ys[(size_t)(q * (ys.size() - 1))];
    root.embed(y0, local_itv(LB2::top(), typename local_itv::UB(c0)));
    std::vector<Leq> leqs;
    if(t % 2 == 0) {
      std::vector<double> d;
      for(auto& v : samples) { d.push_back(v[y0] - v[y1]); }
      std::sort(d.begin(), d.end());
      leqs.push_back(Leq{y0, y1, (float)d[d.size() / 2]});
    }

    NStore a(root), b(root);
    const long before = g_backward_meets;
    iters_v1 += fixpoint(net, a, leqs, deduce_v1);
    iters_v2 += fixpoint(net, b, leqs, deduce_v2);
    (void)before;
    std::fesetround(FE_TONEAREST);

    // Soundness: every sampled solution must be inside the final domains.
    for(auto* st : {&a, &b}) {
      long bad = 0;
      for(auto& v : samples) {
        bool sol = v[y0] <= (double)c0;
        for(const Leq& c : leqs) { sol = sol && (v[c.x] - v[c.y] <= (double)c.k); }
        if(!sol) { continue; }
        if(st->is_bot()) { ++bad; continue; }
        for(int i = 0; i < net.num_neurons; ++i) {
          const double tol = 1e-9 * std::max(1.0, std::fabs(v[i]));
          if(v[i] < (*st)[i].lb().value() - tol || v[i] > (*st)[i].ub().value() + tol) { ++bad; break; }
        }
      }
      (st == &a ? unsound_v1 : unsound_v2) += bad;
    }
    // Equality of the two fixpoints.
    if(a.is_bot() || b.is_bot()) {
      bots += a.is_bot() && b.is_bot();
      equal += (a.is_bot() == b.is_bot());
      if(a.is_bot() != b.is_bot()) { printf("instance %d: v1 bot=%d v2 bot=%d\n", t, (int)(bool)a.is_bot(), (int)(bool)b.is_bot()); }
      continue;
    }
    long m = 0;
    for(int i = 0; i < net.num_neurons; ++i) {
      for(int side = 0; side < 2; ++side) {
        const float x = side == 0 ? a[i].lb().value() : a[i].ub().value();
        const float y = side == 0 ? b[i].lb().value() : b[i].ub().value();
        const long d = ulp_diff(x, y);
        if(d < 0) { ++inf_diff; } else { m = std::max(m, d); }
        if(d != 0) {
          /** Which version is tighter on this bound: a larger lower bound or a smaller upper bound. */
          const bool v2_tighter = side == 0 ? (y > x) : (y < x);
          (v2_tighter ? tighter_v2 : tighter_v1) += 1;
        }
      }
    }
    equal += (m == 0);
    max_ulp = std::max(max_ulp, m);
  }
  printf("instances: %d (both empty: %ld)\n", instances, bots);
  printf("unsound samples: v1 = %ld, v2 = %ld\n", unsound_v1, unsound_v2);
  printf("identical fixpoints: %ld / %d, max difference: %ld ulp, finite/infinite mismatches: %ld\n",
    equal, instances, max_ulp, inf_diff);
  printf("bounds that differ: tighter in v1 = %ld, tighter in v2 = %ld\n", tighter_v1, tighter_v2);
  printf("fixpoint sweeps: v1 = %ld, v2 = %ld\n", iters_v1, iters_v2);
  printf("backward meets performed by v2: %ld\n", g_backward_meets);
  return (unsound_v1 == 0 && unsound_v2 == 0) ? 0 : 1;
}
