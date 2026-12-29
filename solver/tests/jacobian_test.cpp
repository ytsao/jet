// Copyright 2026 Yi-Nung Tsao
//
// Host test of the interval Jacobian of `-jet_var_select smear|abs` (`include/jet_jacobian.hpp`), with the
// real lala types and the propagation of JET (`search_replay_common.hpp`).
//
// On random networks with every kind of layer of JET (dense with ReLU, a residual `Add`, an elementwise
// scale, a convolution, a sigmoid), random input boxes, and rows made of the outputs and of a comparison
// of two outputs, the box is propagated (as a node of the search) and the interval Jacobian of the rows is
// computed on it (`jacobian::reverse_row`, `jacobian::smear`). It checks that
//   1. at every sampled point of the box where no ReLU is at its kink, the gradient of each row,
//      computed exactly by backpropagation in `double`, lies in the interval row of the Jacobian (with a
//      tolerance for the float arithmetic of the heuristic);
//   2. the smear of each input is max over the rows of max(|lb|, |ub|) times the width of the input;
//   3. a node whose input has an infinite bound is reported (`smear` returns false);
//   4. the derivatives with respect to the neurons (`gy`, for the score of the ReLUs): at every sampled
//      point, |d row / d y_n| computed exactly is at most `gy[n]`;
//   5. the bounds of the pre-activations (`preactivation`) contain the pre-activation at every sampled point;
//   6. the relaxed derivatives (CROWN slopes, `-abs_grad relax`): on a box where every ReLU has a phase,
//      they are the exact gradient (the interval Jacobian is then a point); on one ReLU, the slopes of the
//      lower bound of `y` and of `-y`; `relu_gap` and `relax_slope` on small cases.
// It also reports how wide the intervals are compared with the range of the sampled gradients.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/jacobian_test.cpp -o jacobian_test
//   ./jacobian_test [instances=300] [seed=1]

#include "search_replay_common.hpp"
#include "jet_jacobian.hpp"

struct Bounds {
  const NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
};

/** A network with the layers of JET: dense ReLU, a residual add, a scale, a convolution (of the `width`
 * neurons as an image `[1, 1, width]`, by a kernel `[2, 1, 1, 3]` with a padding of 1, then a second
 * one `[1, 2, 1, 3]` with a stride of 2), a sigmoid, and a dense output layer. */
static Net mixed_net(std::mt19937& rng, int n0, int width, int n_out) {
  Net net;
  std::normal_distribution<double> nd(0.0, 0.7), nb(0.0, 0.2);
  auto layer = [&](int kind, int size, int src0, int src1, bool relu, bool sigmoid) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
    L.sigmoid = sigmoid ? 1 : 0;
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back((float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    else if(kind == jet::symbolic::KIND_SCALE) {
      for(int j = 0; j < size; ++j) { net.weights.push_back((float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  layer(jet::symbolic::KIND_INPUT, n0, -1, -1, false, false);
  const int a = layer(jet::symbolic::KIND_AFFINE, width, 0, -1, true, false);
  const int b = layer(jet::symbolic::KIND_AFFINE, width, a, -1, true, false);
  const int c = layer(jet::symbolic::KIND_ADD, width, b, a, true, false);
  const int d = layer(jet::symbolic::KIND_SCALE, width, c, -1, false, false);
  auto conv = [&](int src, int cin, int w, int cout, int stride, bool relu) {
    jet::conv::Conv2d cv;
    cv.cin = cin; cv.h = 1; cv.w = w; cv.cout = cout; cv.kh = 1; cv.kw = 3; cv.sw = stride; cv.pl = cv.pr = 1;
    jet::conv::finish(cv);
    std::vector<float> k((size_t)jet::conv::kernel_size(cv)), b((size_t)jet::conv::num_outputs(cv));
    for(auto& x : k) { x = (float)nd(rng); }
    for(auto& x : b) { x = (float)nb(rng); }
    return add_conv(net, src, cv, k, b, relu);
  };
  const int e1 = conv(d, 1, width, 2, 1, true);
  const int e = conv(e1, 2, width, 1, 2, true);
  const int f = layer(jet::symbolic::KIND_AFFINE, width, e, -1, false, true);
  net.output_layer = layer(jet::symbolic::KIND_AFFINE, n_out, f, -1, false, false);
  return net;
}

/** The pre-activations and outputs of the network at `x`, in `double`. */
static void forward(const Net& net, const std::vector<double>& x, std::vector<double>& p, std::vector<double>& v) {
  p.assign(net.num_neurons, 0.0);
  v.assign(net.num_neurons, 0.0);
  for(int i = 0; i < net.num_inputs(); ++i) { p[i] = v[i] = x[i]; }
  for(int l = 1; l < net.num_layers(); ++l) {
    const LayerInfo& L = net.layers[l];
    const LayerInfo& S = net.layers[L.src0];
    for(int j = 0; j < L.size; ++j) {
      double s;
      if(L.kind == jet::symbolic::KIND_ADD) { s = v[S.base + j] + v[net.layers[L.src1].base + j]; }
      else if(L.kind == jet::symbolic::KIND_SCALE) { s = (double)net.weights[L.weight_base + j] * v[S.base + j] + (double)net.biases[L.bias_base + j]; }
      else if(L.kind == jet::symbolic::KIND_CONV) {
        s = net.biases[L.bias_base + j];
        const auto row = jet::conv::row_of(net, L, j);
        for(int e = 0; e < row.size(); ++e) { int c; const double w = row.term(e, c); if(w != 0.0) { s += w * v[S.base + c]; } }
      }
      else {
        s = net.biases[L.bias_base + j];
        for(int c = 0; c < S.size; ++c) { s += (double)net.weights[L.weight_base + c * L.size + j] * v[S.base + c]; }
      }
      p[L.base + j] = s;
      v[L.base + j] = L.has_relu ? std::max(s, 0.0) : (L.sigmoid ? 1.0 / (1.0 + std::exp(-s)) : s);
    }
  }
}

/** The gradient of the row with respect to the inputs at the point of `p`, `v`, by backpropagation in
 * `double`; `false` if a ReLU is within `kink` of 0 (its derivative is not defined there). */
static bool gradient(const Net& net, const jet::jacobian::Row& row, const std::vector<double>& p, const std::vector<double>& v,
  std::vector<double>& g, double kink, std::vector<double>* dy = nullptr)
{
  if(dy) { dy->assign(net.num_neurons, 0.0); }
  std::vector<double> d(net.num_neurons, 0.0);
  d[row.x] += row.sx;
  if(row.y >= 0) { d[row.y] += row.sy; }
  for(int l = net.num_layers() - 1; l >= 1; --l) {
    const LayerInfo& L = net.layers[l];
    const LayerInfo& S = net.layers[L.src0];
    for(int j = 0; j < L.size; ++j) {
      const int n = L.base + j;
      if(d[n] == 0.0) { continue; }
      if(dy) { (*dy)[n] = d[n]; }
      if(L.has_relu) {
        if(std::fabs(p[n]) < kink) { return false; }
        d[n] *= p[n] > 0 ? 1.0 : 0.0;
      }
      else if(L.sigmoid) { d[n] *= v[n] * (1.0 - v[n]); }
    }
    for(int j = 0; j < L.size; ++j) {
      const double dn = d[L.base + j];
      if(dn == 0.0) { continue; }
      if(L.kind == jet::symbolic::KIND_ADD) { d[S.base + j] += dn; d[net.layers[L.src1].base + j] += dn; }
      else if(L.kind == jet::symbolic::KIND_SCALE) { d[S.base + j] += (double)net.weights[L.weight_base + j] * dn; }
      else if(L.kind == jet::symbolic::KIND_CONV) {
        const auto row = jet::conv::row_of(net, L, j);
        for(int e = 0; e < row.size(); ++e) { int c; const double w = row.term(e, c); if(w != 0.0) { d[S.base + c] += w * dn; } }
      }
      else {
        for(int c = 0; c < S.size; ++c) { d[S.base + c] += (double)net.weights[L.weight_base + c * L.size + j] * dn; }
      }
    }
  }
  g.assign(d.begin(), d.begin() + net.num_inputs());
  return true;
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  long checked = 0, outside = 0, smear_bad = 0, kinks = 0, empty = 0;
  long gy_checked = 0, gy_bad = 0, pre_checked = 0, pre_bad = 0, stable_boxes = 0, relax_checked = 0, relax_bad = 0;
  double sum_ratio = 0; long ratios = 0;
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + (int)(rng() % 5);
    const int n_out = 2 + (int)(rng() % 2);
    Net net = (t % 2 == 0) ? mixed_net(rng, n0, 4 + (int)(rng() % 5), n_out)
                           : make_net(rng, n0, 4 + (int)(rng() % 8), 1 + (int)(rng() % 3), t % 4 == 1, n_out);
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.01, 0.5), u01(0, 1);
    std::vector<double> lo(n0), hi(n0);
    NStore st(AType{0}, net.num_neurons);
    for(int i = 0; i < n0; ++i) {
      const double c = uc(rng), w = (t % 3 == 2) ? uw(rng) * 1e-3 : uw(rng);
      lo[i] = (float)(c - w); hi[i] = (float)(c + w);
      st.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
    }
    Prop prop;
    Propagator propagate(net, prop, t % 3 == 0, false);
    propagate(st);
    std::fesetround(FE_TONEAREST);
    if(st.is_bot()) { ++empty; continue; }
    const LayerInfo& O = net.layers[net.output_layer];
    std::vector<jet::jacobian::Row> rows;
    for(int j = 0; j < O.size; ++j) { rows.push_back(jet::jacobian::Row{O.base + j, -1, 1.0f, 0.0f}); }
    rows.push_back(jet::jacobian::Row{O.base, O.base + 1, 1.0f, -1.0f});
    SeqGroup g;
    Bounds bounds{st};
    std::vector<bound_type> glo(net.num_neurons), ghi(net.num_neurons), smear(n0);
    std::vector<std::vector<bound_type>> rlo(rows.size()), rhi(rows.size());
    for(size_t r = 0; r < rows.size(); ++r) {
      jet::jacobian::reverse_row<bound_type>(g, net, bounds, rows[r], glo.data(), ghi.data());
      rlo[r].assign(glo.begin(), glo.begin() + n0);
      rhi[r].assign(ghi.begin(), ghi.begin() + n0);
    }
    int bad = 0;
    const bool ok = jet::jacobian::smear<bound_type>(g, net, bounds, rows, (int)rows.size(), glo.data(), ghi.data(), smear.data(), &bad);
    /** 2. The smear. */
    for(int k = 0; k < n0 && ok; ++k) {
      double m = 0;
      for(size_t r = 0; r < rows.size(); ++r) { m = std::max(m, std::max(std::fabs((double)rlo[r][k]), std::fabs((double)rhi[r][k]))); }
      const double expect = m * ((double)st[k].ub().value() - (double)st[k].lb().value());
      if(std::fabs(expect - (double)smear[k]) > 1e-5 * (1 + std::fabs(expect))) {
        if(smear_bad < 5) { printf("  SMEAR: instance %d, input %d: %g instead of %g\n", t, k, (double)smear[k], expect); }
        ++smear_bad;
      }
    }
    if(!ok) { ++smear_bad; continue; }
    /** 4-6. The derivatives with respect to the neurons, the bounds of the pre-activations, the relaxed
     * derivatives. */
    const int N = net.num_neurons;
    std::vector<bound_type> gy(N), plb(N, 0), pub(N, 0), rsmear(n0), rgy(N);
    jet::jacobian::smear<bound_type>(g, net, bounds, rows, (int)rows.size(), glo.data(), ghi.data(), smear.data(), &bad, gy.data());
    jet::jacobian::preactivation<bound_type>(g, net, bounds, plb.data(), pub.data());
    bool stable = true;
    for(int l = 1; l < net.num_layers(); ++l) {
      const LayerInfo& L = net.layers[l];
      for(int j = 0; j < L.size && L.has_relu; ++j) {
        const int n = L.base + j;
        if(!(st[n].ub().value() <= 0 || st[n].lb().value() > 0 || plb[n] >= 0 || pub[n] <= 0)) { stable = false; }
      }
      if(L.sigmoid) { stable = false; }
    }
    if(stable) {
      ++stable_boxes;
      for(size_t r = 0; r < rows.size(); ++r) {
        jet::jacobian::reverse_row<bound_type>(g, net, bounds, rows[r], glo.data(), ghi.data(), nullptr, plb.data(), pub.data());
        for(int k = 0; k < n0; ++k) {
          ++relax_checked;
          const double tol = 1e-4 * (1.0 + std::fabs((double)rlo[r][k]) + std::fabs((double)rhi[r][k]));
          if(std::fabs((double)glo[k] - (double)ghi[k]) > 0 || (double)glo[k] < (double)rlo[r][k] - tol || (double)glo[k] > (double)rhi[r][k] + tol) {
            if(relax_bad < 5) { printf("  RELAX: instance %d, row %zu, input %d: %g not the point [%g, %g]\n", t, r, k, (double)glo[k], (double)rlo[r][k], (double)rhi[r][k]); }
            ++relax_bad;
          }
        }
      }
    }
    /** 1. The gradients at sampled points. */
    std::vector<double> x(n0), p, v, grad;
    std::vector<std::vector<double>> gmin(rows.size(), std::vector<double>(n0, 1e300)), gmax(rows.size(), std::vector<double>(n0, -1e300));
    for(int s = 0; s < 400; ++s) {
      for(int i = 0; i < n0; ++i) { x[i] = (double)st[i].lb().value() + ((double)st[i].ub().value() - (double)st[i].lb().value()) * u01(rng); }
      forward(net, x, p, v);
      for(int l = 1; l < net.num_layers(); ++l) {
        const LayerInfo& L = net.layers[l];
        if(!L.has_relu && !L.sigmoid) { continue; }
        for(int j = 0; j < L.size; ++j) {
          const int n = L.base + j;
          ++pre_checked;
          const double tol = 1e-4 * (1.0 + std::fabs(p[n]));
          if(p[n] < (double)plb[n] - tol || p[n] > (double)pub[n] + tol) {
            if(pre_bad < 5) { printf("  PRE: instance %d, neuron %d: %.9g not in [%.9g, %.9g]\n", t, n, p[n], (double)plb[n], (double)pub[n]); }
            ++pre_bad;
          }
        }
      }
      for(size_t r = 0; r < rows.size(); ++r) {
        std::vector<double> dy;
        if(!gradient(net, rows[r], p, v, grad, 1e-9, &dy)) { ++kinks; continue; }
        for(int n = n0; n < N; ++n) {
          ++gy_checked;
          if(std::fabs(dy[n]) > (double)gy[n] + 1e-4 * (1.0 + (double)gy[n])) {
            if(gy_bad < 5) { printf("  GY: instance %d, row %zu, neuron %d: |%.9g| > %.9g\n", t, r, n, dy[n], (double)gy[n]); }
            ++gy_bad;
          }
        }
        for(int k = 0; k < n0; ++k) {
          ++checked;
          const double tol = 1e-4 * (1.0 + std::fabs((double)rlo[r][k]) + std::fabs((double)rhi[r][k]));
          if(grad[k] < (double)rlo[r][k] - tol || grad[k] > (double)rhi[r][k] + tol) {
            if(outside < 5) { printf("  OUTSIDE: instance %d, row %zu, input %d: %.9g not in [%.9g, %.9g]\n", t, r, k, grad[k], (double)rlo[r][k], (double)rhi[r][k]); }
            ++outside;
          }
          gmin[r][k] = std::min(gmin[r][k], grad[k]);
          gmax[r][k] = std::max(gmax[r][k], grad[k]);
        }
      }
    }
    for(size_t r = 0; r < rows.size(); ++r) {
      for(int k = 0; k < n0; ++k) {
        const double w = (double)rhi[r][k] - (double)rlo[r][k];
        if(gmax[r][k] >= gmin[r][k] && w > 0) { sum_ratio += (gmax[r][k] - gmin[r][k]) / w; ++ratios; }
      }
    }
  }
  /** 3. An infinite input bound. */
  long infinite_ok = 0;
  {
    std::mt19937 r2(7);
    Net net = make_net(r2, 3, 5, 2, false, 2);
    NStore st(AType{0}, net.num_neurons);
    st.embed(0, local_itv(LB2(-1.0f), UB2::top()));
    st.embed(1, local_itv(LB2(-1.0f), UB2(1.0f)));
    st.embed(2, local_itv(LB2(-1.0f), UB2(1.0f)));
    const LayerInfo& O = net.layers[net.output_layer];
    std::vector<jet::jacobian::Row> rows{jet::jacobian::Row{O.base, -1, 1.0f, 0.0f}};
    SeqGroup g;
    Bounds bounds{st};
    std::vector<bound_type> glo(net.num_neurons), ghi(net.num_neurons), smear(3);
    int bad = 0;
    infinite_ok = !jet::jacobian::smear<bound_type>(g, net, bounds, rows, 1, glo.data(), ghi.data(), smear.data(), &bad);
  }
  /** 6. One ReLU: y = max(x, 0), x in [-1, 3] then [-3, 1]; the gap and the slopes of a sigmoid. */
  long unit_bad = 0;
  {
    LayerInfo R{};
    R.has_relu = 1;
    using jet::jacobian::relax_slope;
    unit_bad += relax_slope<bound_type>(R, 1.0f, 0.0f, 3.0f, -1.0f, 3.0f) != 1.0f;      // y >= x (u > -l)
    unit_bad += relax_slope<bound_type>(R, -1.0f, 0.0f, 3.0f, -1.0f, 3.0f) != 0.75f;    // -y >= -3/4 (x + 1)
    unit_bad += relax_slope<bound_type>(R, 1.0f, 0.0f, 1.0f, -3.0f, 1.0f) != 0.0f;      // y >= 0 (u < -l)
    unit_bad += relax_slope<bound_type>(R, -1.0f, 0.0f, 1.0f, -3.0f, 1.0f) != 0.25f;    // chord 1 / 4
    unit_bad += relax_slope<bound_type>(R, 1.0f, 0.5f, 3.0f, -1.0f, 3.0f) != 1.0f;      // active
    unit_bad += relax_slope<bound_type>(R, -1.0f, 0.0f, 0.0f, -1.0f, 0.0f) != 0.0f;     // inactive
    unit_bad += std::fabs(jet::jacobian::relu_gap<bound_type>(-1.0f, 3.0f) - 0.75f) > 1e-6;
    unit_bad += jet::jacobian::relu_gap<bound_type>(0.5f, 3.0f) != 0.0f;
    unit_bad += jet::jacobian::relu_gap<bound_type>(-2.0f, 0.0f) != 0.0f;
    unit_bad += jet::jacobian::relu_gap<bound_type>(-INFINITY, 2.0f) != 2.0f;
    LayerInfo S{};
    S.sigmoid = 1;
    const bound_type sl = relax_slope<bound_type>(S, 1.0f, 0.2f, 0.8f, -1.0f, 1.0f);
    const bound_type su = relax_slope<bound_type>(S, -1.0f, 0.2f, 0.8f, -1.0f, 1.0f);
    unit_bad += !(sl >= 0 && sl <= 0.25f && su >= 0 && su <= 0.25f);
  }
  printf("derivatives with respect to the neurons: %ld checked, %ld above gy; pre-activations: %ld checked, %ld outside\n",
    gy_checked, gy_bad, pre_checked, pre_bad);
  printf("relaxed derivatives on %ld boxes where every ReLU has a phase: %ld checked, %ld different; %ld wrong unit cases\n",
    stable_boxes, relax_checked, relax_bad, unit_bad);
  printf("%d instances (%ld empty after propagation): %ld gradients checked, %ld outside the interval Jacobian, %ld samples at a kink; %ld wrong smears\n",
    instances, empty, checked, outside, kinks, smear_bad);
  printf("mean (range of the sampled gradients) / (width of the interval): %.3f\n", ratios ? sum_ratio / ratios : 0.0);
  printf("an infinite input bound is reported: %s\n", infinite_ok ? "yes" : "NO");
  const bool pass = outside == 0 && smear_bad == 0 && checked > 0 && infinite_ok && gy_bad == 0 && gy_checked > 0
    && pre_bad == 0 && pre_checked > 0 && relax_bad == 0 && relax_checked > 0 && unit_bad == 0;
  printf("%s\n", pass ? "all checks passed" : "SOME CHECKS FAILED");
  return pass ? 0 : 1;
}
