// Copyright 2026 Yi-Nung Tsao
//
// Host test of the sigmoid activation of `-arch jet` (`include/jet_sigmoid.hpp` and its uses), against
// a reference computed in `long double` (about 1e-19 relative, far below the margin 1e-12 of the
// enclosures):
//   A. the enclosures of sigmoid, of its derivative and of logit, in `double` and in `float`, on
//      ordinary, tiny, huge and infinite arguments;
//   B. the two lines of `sigmoid::relax` on random intervals (convex, concave, across 0, tiny, huge):
//      a_L z + b_L <= sigmoid(z) <= a_U z + b_U on sampled points and the ends, and a_L, a_U >= 0;
//   C. the propagator `sigmoid::tell`: every pair (p, sigmoid(p)) inside the two intervals stays inside
//      after it;
//   D. the deduction of a sigmoid neuron (`affine_v2::deduce` with ACT_SIGMOID, forward and backward);
//   E. random networks with sigmoid layers (and ReLU and residual layers): the interval fixpoint and
//      the symbolic pass (`Propagator`, the forms relaxed by `sigmoid::relax`, with the clipping of the
//      inputs) keep every sampled solution, and `candidates::evaluate` encloses the network on points.
// Every check counts violations; the test fails if any is found.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/sigmoid_test.cpp -o sigmoid_test
//   ./sigmoid_test [instances=200] [seed=1]

#include "search_replay_common.hpp"
#include "jet_sigmoid.hpp"
#include <map>
#include <string>

namespace sg = jet::sigmoid;
using LD = long double;

static LD sig_ref(LD z) { return z >= 0 ? 1.0L / (1.0L + expl(-z)) : expl(z) / (1.0L + expl(z)); }
static LD dsig_ref(LD z) { const LD e = expl(-fabsl(z)); return e / ((1.0L + e) * (1.0L + e)); }
static LD logit_ref(LD y) { return logl(y) - log1pl(-y); }

static long errors = 0;
static std::map<std::string, long> error_kinds;
static void fail(const char* what, double a, double b, double c) {
  if(error_kinds[what]++ < 3) { printf("  VIOLATION %s: %.17g %.17g %.17g\n", what, a, b, c); }
  ++errors;
}

/** The reference network in `long double`. */
static std::vector<LD> eval_ld(const Net& net, const std::vector<double>& x) {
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
      v[L.base + j] = L.has_relu ? (s > 0 ? s : 0.0L) : (L.sigmoid ? sig_ref(s) : s);
    }
  }
  return v;
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 200;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 gen(seed);
  std::uniform_real_distribution<double> u01(0, 1);
  auto rnd_z = [&]() -> double {
    const int kind = gen() % 6;
    if(kind == 0) { return (u01(gen) - 0.5) * 8; }
    if(kind == 1) { return (u01(gen) - 0.5) * 1e-6; }
    if(kind == 2) { return (u01(gen) - 0.5) * 100; }
    if(kind == 3) { return (u01(gen) - 0.5) * 2000; }
    if(kind == 4) { return (float)((u01(gen) - 0.5) * 30); }
    return (u01(gen) < 0.5 ? -1 : 1) * std::pow(10.0, (u01(gen) - 0.5) * 10);
  };

  // A. Scalar enclosures.
  long scalar_checks = 0;
  const double specials[] = {0.0, -0.0, 1e-300, -1e-300, 36.7, -36.7, 700, -700, 745, -745, 800, -800, 1e30, -1e30,
    battery::limits<double>::inf(), battery::limits<double>::neg_inf()};
  std::vector<double> zs(std::begin(specials), std::end(specials));
  for(int t = 0; t < 200000; ++t) { zs.push_back(rnd_z()); }
  for(double z : zs) {
    const LD r = std::isinf(z) ? (z > 0 ? 1.0L : 0.0L) : sig_ref(z);
    ++scalar_checks;
    if(!(sg::lb_d(z) <= r) || !(r <= sg::ub_d(z))) { fail("sigmoid double", z, sg::lb_d(z), sg::ub_d(z)); }
    const float zf = (float)z;
    const LD rf = std::isinf(zf) ? (zf > 0 ? 1.0L : 0.0L) : sig_ref(zf);
    if(!(sg::lb<float>(zf) <= rf) || !(rf <= sg::ub<float>(zf))) { fail("sigmoid float", zf, sg::lb<float>(zf), sg::ub<float>(zf)); }
    if(!std::isinf(z) && !(sg::deriv_lb_d(z) <= dsig_ref(z))) { fail("derivative double", z, sg::deriv_lb_d(z), (double)dsig_ref(z)); }
    if(!std::isinf(zf) && !(sg::deriv_lb<float>(zf) <= dsig_ref(zf))) { fail("derivative float", zf, sg::deriv_lb<float>(zf), (double)dsig_ref(zf)); }
  }
  /** logit on (0, 1), and its ends. */
  for(int t = 0; t < 200000; ++t) {
    double y;
    const int kind = gen() % 4;
    if(kind == 0) { y = u01(gen); }
    else if(kind == 1) { y = std::pow(10.0, -u01(gen) * 40); }
    else if(kind == 2) { y = 1.0 - std::pow(10.0, -u01(gen) * 15); }
    else { y = (float)u01(gen); }
    if(!(y > 0 && y < 1)) { continue; }
    ++scalar_checks;
    const LD L = logit_ref(y);
    if(!(sg::logit_lb_d(y) <= L) || !(L <= sg::logit_ub_d(y))) { fail("logit double", y, sg::logit_lb_d(y), sg::logit_ub_d(y)); }
    const float yf = (float)y;
    if(yf > 0 && yf < 1) {
      const LD Lf = logit_ref(yf);
      if(!(sg::logit_lb<float>(yf) <= Lf) || !(Lf <= sg::logit_ub<float>(yf))) { fail("logit float", yf, sg::logit_lb<float>(yf), sg::logit_ub<float>(yf)); }
    }
  }
  if(!(sg::logit_lb_d(0.0) == battery::limits<double>::neg_inf()) || !(sg::logit_ub_d(1.0) == battery::limits<double>::inf())
    || !(sg::logit_lb_d(1.0) == battery::limits<double>::inf()) || !(sg::logit_ub_d(0.0) == battery::limits<double>::neg_inf()))
  { fail("logit ends", 0, 0, 0); }
  printf("A. scalar enclosures: %ld checks\n", scalar_checks);

  // B. Relaxation lines.
  long relax_checks = 0, relax_cases[3] = {0, 0, 0};
  double gap_sum = 0; long gap_n = 0;
  for(int t = 0; t < 100000; ++t) {
    float l = (float)rnd_z(), u = (float)rnd_z();
    if(t % 7 == 0) { u = std::nextafter(l, 1e30f); }
    if(l > u) { std::swap(l, u); }
    if(!std::isfinite(l) || !std::isfinite(u)) { continue; }
    float aL, bL, aU, bU;
    sg::relax<float>(l, u, aL, bL, aU, bU);
    relax_cases[u <= 0 ? 0 : (l >= 0 ? 1 : 2)]++;
    if(!(aL >= 0) || !(aU >= 0)) { fail("relax slope", l, aL, aU); }
    for(int k = 0; k < 40; ++k) {
      LD z = (k == 0) ? (LD)l : (k == 1 ? (LD)u : (k == 2 && l < 0 && u > 0 ? 0.0L : (LD)l + ((LD)u - (LD)l) * (LD)u01(gen)));
      if(z < l) { z = l; }
      if(z > u) { z = u; }
      const LD s = sig_ref(z);
      const LD lo = (LD)aL * z + (LD)bL, hi = (LD)aU * z + (LD)bU;
      ++relax_checks;
      if(!(lo <= s) || !(s <= hi)) { fail("relax line", (double)z, (double)(lo - s), (double)(hi - s)); }
      if(k == 3) { gap_sum += (double)(hi - lo); ++gap_n; }
    }
  }
  printf("B. relaxation: %ld points (intervals: %ld convex, %ld concave, %ld across 0), mean gap %.4g\n",
    relax_checks, relax_cases[0], relax_cases[1], relax_cases[2], gap_sum / std::max(1L, gap_n));

  // C. The propagator on two intervals.
  long tell_checks = 0;
  for(int t = 0; t < 50000; ++t) {
    float pl = (float)rnd_z(), pu = (float)rnd_z();
    if(pl > pu) { std::swap(pl, pu); }
    float yl = (float)u01(gen), yu = (float)u01(gen);
    if(yl > yu) { std::swap(yl, yu); }
    if(t % 5 == 0) { yl = 0; }
    if(t % 9 == 0) { yu = 1; }
    lala::FInterval<float> y(yl, yu), p(pl, pu);
    sg::tell<float>(y, p);
    for(int k = 0; k < 20; ++k) {
      const LD z = (LD)pl + ((LD)pu - (LD)pl) * (LD)u01(gen);
      const LD s = sig_ref(z);
      if(!(s >= yl && s <= yu)) { continue; }   // not a solution of the two intervals.
      ++tell_checks;
      if(p.is_bot() || y.is_bot() || z < p.lb().load() || z > p.ub().load() || s < y.lb().load() || s > y.ub().load()) {
        fail("tell", (double)z, (double)s, p.is_bot() ? 1.0 : 0.0);
      }
    }
  }
  printf("C. tell: %ld solutions kept\n", tell_checks);

  // D. One sigmoid neuron by affine_v2::deduce, forward and backward.
  long neuron_checks = 0, narrowed = 0;
  for(int t = 0; t < 20000; ++t) {
    const int fan = 1 + gen() % 6;
    NStore st(AType{0}, fan + 1);
    std::vector<float> w(fan), lo(fan), hi(fan);
    std::normal_distribution<double> nd(0, 1.5);
    for(int c = 0; c < fan; ++c) {
      w[c] = (float)nd(gen);
      const double cc = nd(gen), r = 0.05 + u01(gen);
      lo[c] = (float)(cc - r); hi[c] = (float)(cc + r);
      st.embed(c, local_itv(LB2(lo[c]), UB2(hi[c])));
    }
    const float bias = (float)nd(gen);
    float ty_l = (float)(u01(gen) * 0.6), ty_u = (float)(ty_l + u01(gen) * 0.6);
    if(t % 3 == 0) { ty_l = 0; ty_u = 1; }
    st.embed(fan, local_itv(LB2(ty_l), UB2(ty_u)));
    NeuronsAccess acc{st};
    jet::affine_v2::deduce<float>(acc, [&](int c) { return w[c]; }, 0, fan, fan, bias, jet::ACT_SIGMOID, true);
    std::fesetround(FE_TONEAREST);
    for(int c = 0; c < fan; ++c) { narrowed += (st[c].lb().value() > lo[c] || st[c].ub().value() < hi[c]); }
    for(int k = 0; k < 30; ++k) {
      std::vector<LD> x(fan);
      LD z = bias;
      for(int c = 0; c < fan; ++c) { x[c] = (LD)lo[c] + ((LD)hi[c] - (LD)lo[c]) * (LD)u01(gen); z += (LD)w[c] * x[c]; }
      const LD y = sig_ref(z);
      if(!(y >= ty_l && y <= ty_u)) { continue; }
      ++neuron_checks;
      bool ok = !st.is_bot() && y >= st[fan].lb().value() && y <= st[fan].ub().value();
      for(int c = 0; ok && c < fan; ++c) { ok = x[c] >= st[c].lb().value() && x[c] <= st[c].ub().value(); }
      if(!ok) { fail("neuron deduce", (double)z, (double)y, st.is_bot() ? 1.0 : 0.0); }
    }
  }
  printf("D. sigmoid neuron (affine_v2::deduce): %ld solutions kept, %ld input bounds narrowed by the backward pass\n", neuron_checks, narrowed);

  // E. Networks.
  long sample_checks = 0, eval_checks = 0, nodes = 0, bot_nodes = 0;
  double width_interval = 0, width_symbolic = 0;
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + gen() % 4;
    Net net = make_net(gen, n0, 3 + gen() % 5, 2 + gen() % 2, (t % 3) == 1, 2);
    /** The hidden activations become sigmoids, except one layer in four (kept as ReLU). */
    int li = 0;
    for(auto& L : net.layers) {
      if(L.has_relu && (li++ % 4) != 3) { L.has_relu = 0; L.sigmoid = 1; }
    }
    std::vector<double> lo(n0), hi(n0);
    for(int i = 0; i < n0; ++i) { const double c = (u01(gen) - 0.5) * 2, r = 0.05 + u01(gen); lo[i] = (float)(c - r); hi[i] = (float)(c + r); }
    std::vector<std::vector<double>> xs;
    std::vector<std::vector<LD>> vs;
    for(int s = 0; s < 2000; ++s) {
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(gen); }
      xs.push_back(x); vs.push_back(eval_ld(net, x));
    }
    const int y0 = net.layers[net.output_layer].base;
    std::vector<LD> ys;
    for(auto& v : vs) { ys.push_back(v[y0]); }
    std::sort(ys.begin(), ys.end());
    const float c0 = (float)ys[(size_t)((0.05 + 0.5 * u01(gen)) * (ys.size() - 1))];
    Prop prop;
    if(t % 2 == 0) { prop.leqs.push_back(NeuronLeq{y0, y0 + 1, (float)(ys[ys.size() / 2] - ys[0]) * 0.1f}); }
    for(int mode = 0; mode < 2; ++mode) {
      NStore st(AType{0}, net.num_neurons);
      for(int i = 0; i < n0; ++i) { st.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i]))); }
      st.embed(y0, local_itv(LB2::top(), UB2(c0)));
      Propagator p(net, prop, mode == 1, mode == 1);
      p(st);
      std::fesetround(FE_TONEAREST);
      ++nodes;
      bot_nodes += st.is_bot();
      if(!st.is_bot()) { (mode == 0 ? width_interval : width_symbolic) += st[y0 + 1].ub().value() - st[y0 + 1].lb().value(); }
      for(size_t s = 0; s < xs.size(); ++s) {
        const auto& v = vs[s];
        bool sol = v[y0] <= (LD)c0;
        for(const NeuronLeq& q : prop.leqs) { sol = sol && v[q.x] - v[q.y] <= (LD)q.k; }
        if(!sol) { continue; }
        ++sample_checks;
        bool ok = !st.is_bot();
        for(int i = 0; ok && i < net.num_neurons; ++i) {
          ok = v[i] >= (LD)st[i].lb().value() && v[i] <= (LD)st[i].ub().value();
          if(!ok) { fail(mode ? "network symbolic" : "network interval", (double)v[i], st[i].lb().value(), st[i].ub().value()); }
        }
        if(st.is_bot()) { fail(mode ? "network symbolic (bot)" : "network interval (bot)", t, s, 0); }
      }
    }
    /** `candidates::evaluate` on points (inputs exact floats). */
    for(int s = 0; s < 50; ++s) {
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = (float)(lo[i] + (hi[i] - lo[i]) * u01(gen)); }
      std::vector<double> elo(net.num_neurons, 0), ehi(net.num_neurons, 0);
      for(int i = 0; i < n0; ++i) { elo[i] = ehi[i] = x[i]; }
      SeqGroup g;
      jet::candidates::evaluate(g, net, elo.data(), ehi.data());
      std::fesetround(FE_TONEAREST);
      const auto v = eval_ld(net, x);
      for(int i = 0; i < net.num_neurons; ++i) {
        ++eval_checks;
        if(!(elo[i] <= v[i] && v[i] <= ehi[i])) { fail("evaluate", (double)v[i], elo[i], ehi[i]); }
      }
    }
  }
  printf("E. networks: %d instances, %ld nodes (%ld empty), %ld sampled solutions kept, %ld neurons enclosed by evaluate\n",
    instances, nodes, bot_nodes, sample_checks, eval_checks);
  printf("   mean width of Y_1: interval fixpoint %.4g, with the symbolic pass %.4g\n",
    width_interval / std::max(1, instances), width_symbolic / std::max(1, instances));
  for(const auto& [k, n] : error_kinds) { printf("  %s: %ld\n", k.c_str(), n); }
  printf("violations: %ld\n", errors);
  return errors == 0 ? 0 : 1;
}
