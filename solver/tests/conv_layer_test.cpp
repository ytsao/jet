// Copyright 2026 Yi-Nung Tsao
//
// Host test of the convolutions of `-arch jet` (`KIND_CONV`, `LAYER_CONV`, `include/jet_conv.hpp`): the
// enumeration of their terms from the kernel, and the propagators on such layers.
//
//   A. The terms. On random 2D convolutions (channels, kernels, strides, pads, dilations, groups, zeros in
//      the kernel), the terms of each row (`conv::Row`) evaluated in `double` give the convolution
//      computed from its definition; the sources of the terms of nonzero weight increase and are in the
//      input; the terms of nonzero weight of the columns (`conv::Column`) are exactly those of the rows,
//      transposed, with increasing targets; `conv::num_terms` counts the terms inside the input;
//      `conv::reshape` follows the rules of ONNX `Reshape`.
//   B. Dense and convolution twins. A network of convolutions is built twice: with dense layers
//      (`KIND_AFFINE`, the matrix of each convolution built from its definition, zeros stored) and with
//      convolutions (`KIND_CONV`, the kernel only). On random input boxes and properties, every propagator
//      gives the same store, bit for bit: the interval fixpoint (`affine_v2::deduce_indexed`, forward
//      and backward projections, and forward only), the sweeps of `-jet_interval_prop forward_backward`,
//      the symbolic pass (with and without `-jet_sym_clip_hidden`), the backward contractor (`spec`, `all`,
//      with `-jet_bwd_clip` and `-jet_bwd_et`); and `candidates::evaluate` gives the same intervals.
//   C. Soundness: the propagations of B contain the evaluation in `double` (of the dense twin) of
//      sampled points of the box that satisfy the property (none is cut off).
//   D. With `JET_WITH_SCIP`: `scip_under::solve_node` gives the same answer on both twins.
//
// Build (from the solver directory, with the lala dependencies of third_party, see run_host_tests.sh):
//   clang++ -std=c++20 -O2 -frounding-math -pthread -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../third_party/cuda-battery/include -I../third_party/lala-core/include
//     -I../third_party/lala-interval/include -I../third_party/lala-power/include
//     tests/conv_layer_test.cpp -o conv_layer_test
//   ./conv_layer_test [instances=100] [seed=1]
// (add -DJET_WITH_SCIP -I$SCIP/include ... -L$SCIP/lib -lscip for D).

#include "search_replay_common.hpp"
#include "jet_conv.hpp"
#ifdef JET_WITH_SCIP
#include "jet_scip.hpp"
#endif
#include <cstring>
#include <map>
#include <string>

using jet::symbolic::KIND_INPUT;
using jet::symbolic::KIND_AFFINE;
using jet::symbolic::KIND_CONV;
using jet::symbolic::KIND_ADD;
using jet::symbolic::KIND_SCALE;

static int failures = 0;
#define CHECK(cond, ...) do { if(!(cond)) { ++failures; if(failures <= 30) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } } while(0)

// --------------------------------------------------------------- A. the terms -------------
/** The output `(o, y, xx)` of the convolution at `x`, from its definition. */
static double direct_conv(const jet::conv::Conv2d& c, const std::vector<float>& w, const std::vector<double>& x,
  int o, int y, int xx)
{
  const int cin_g = c.cin / c.group, cout_g = c.cout / c.group, g = o / cout_g;
  double s = 0.0;
  for(int i = 0; i < cin_g; ++i) {
    for(int u = 0; u < c.kh; ++u) {
      for(int v = 0; v < c.kw; ++v) {
        const int iy = y * c.sh - c.pt + u * c.dh, ix = xx * c.sw - c.pl + v * c.dw;
        if(iy < 0 || iy >= c.h || ix < 0 || ix >= c.w) { continue; }
        s += (double)w[((o * cin_g + i) * c.kh + u) * c.kw + v] * x[((g * cin_g + i) * c.h + iy) * c.w + ix];
      }
    }
  }
  return s;
}

/** The matrix of the convolution (column-major, `wd[src * size + j]`, zeros stored), from its definition,
 * and the number of kernel positions inside the input. */
static std::vector<float> dense_matrix(const jet::conv::Conv2d& c, const std::vector<float>& w, int64_t* inside = nullptr) {
  const int size = (int)jet::conv::num_outputs(c), fan = c.cin * c.h * c.w;
  const int cin_g = c.cin / c.group, cout_g = c.cout / c.group;
  std::vector<float> wd((size_t)fan * size, 0.0f);
  int64_t n = 0;
  for(int o = 0; o < c.cout; ++o) {
    for(int y = 0; y < c.ho; ++y) {
      for(int xx = 0; xx < c.wo; ++xx) {
        const int j = (o * c.ho + y) * c.wo + xx;
        for(int i = 0; i < cin_g; ++i) {
          for(int u = 0; u < c.kh; ++u) {
            for(int v = 0; v < c.kw; ++v) {
              const int iy = y * c.sh - c.pt + u * c.dh, ix = xx * c.sw - c.pl + v * c.dw;
              if(iy < 0 || iy >= c.h || ix < 0 || ix >= c.w) { continue; }
              const int src = (((o / cout_g) * cin_g + i) * c.h + iy) * c.w + ix;
              wd[(size_t)src * size + j] = w[((o * cin_g + i) * c.kh + u) * c.kw + v];
              ++n;
            }
          }
        }
      }
    }
  }
  if(inside) { *inside = n; }
  return wd;
}

static jet::conv::Conv2d random_conv(std::mt19937& rng, int cin, int h, int w) {
  jet::conv::Conv2d c;
  std::uniform_int_distribution<int> k(1, 3), st(1, 2), pd(0, 1), dl(1, 2);
  c.cin = cin; c.h = h; c.w = w;
  c.group = (cin % 2 == 0 && rng() % 3 == 0) ? 2 : 1;
  c.cout = c.group * (1 + (int)(rng() % 3));
  c.kh = k(rng); c.kw = k(rng); c.sh = st(rng); c.sw = st(rng);
  c.pt = pd(rng); c.pl = pd(rng); c.pb = pd(rng); c.pr = pd(rng);
  if(rng() % 4 == 0) { c.pt = c.pl = c.pb = c.pr = 2; }
  c.dh = (rng() % 4 == 0) ? dl(rng) : 1; c.dw = (rng() % 4 == 0) ? dl(rng) : 1;
  return c;
}

static void test_terms(std::mt19937& rng, int instances) {
  int done = 0;
  for(int t = 0; t < instances; ++t) {
    const int cin = 1 + (int)(rng() % 4), h = 2 + (int)(rng() % 6), w = 2 + (int)(rng() % 6);
    jet::conv::Conv2d c = random_conv(rng, cin, h, w);
    if(!jet::conv::finish(c)) { continue; }
    const int size = (int)jet::conv::num_outputs(c), fan = c.cin * c.h * c.w;
    std::vector<float> kw((size_t)jet::conv::kernel_size(c));
    std::normal_distribution<double> nd(0.0, 1.0);
    const bool zeros = t % 2 == 0;  // half of the kernels have zeros, the others none (to count the terms)
    for(auto& v : kw) { v = (zeros && rng() % 5 == 0) ? 0.0f : (float)nd(rng); }
    const jet::conv::Conv2d& cr = c;
    std::vector<double> x(fan);
    for(auto& v : x) { v = nd(rng); }
    /** The terms of nonzero weight of the rows, transposed: `cols[src]` = (target, weight), increasing targets. */
    std::vector<std::vector<std::pair<int, float>>> cols(fan);
    int64_t nonzero = 0;
    for(int o = 0; o < c.cout; ++o) {
      for(int y = 0; y < c.ho; ++y) {
        for(int xx = 0; xx < c.wo; ++xx) {
          const int j = (o * c.ho + y) * c.wo + xx;
          jet::conv::Row<const float*> row(cr, kw.data(), j);
          CHECK(row.size() == (c.cin / c.group) * c.kh * c.kw, "row size");
          double s = 0.0;
          int last = -1;
          for(int e = 0; e < row.size(); ++e) {
            int src = -1;
            const float wt = row.term(e, src);
            CHECK(src >= 0 && src < fan, "row %d: term %d has the source %d", j, e, src);
            if(wt == 0.0f) { continue; }
            CHECK(src > last, "row %d: sources not increasing", j);
            last = src;
            s += (double)wt * x[src];
            cols[src].push_back({j, wt});
            ++nonzero;
          }
          const double d = direct_conv(c, kw, x, o, y, xx);
          CHECK(std::fabs(s - d) <= 1e-9 * (1.0 + std::fabs(d)), "row %d gives %g instead of %g", j, s, d);
        }
      }
    }
    int64_t inside = 0;
    dense_matrix(c, kw, &inside);
    CHECK(jet::conv::num_terms(c) == inside, "num_terms %lld instead of %lld", (long long)jet::conv::num_terms(c), (long long)inside);
    if(!zeros) { CHECK(nonzero == inside, "%lld terms of nonzero weight instead of %lld", (long long)nonzero, (long long)inside); }
    for(int src = 0; src < fan; ++src) {
      jet::conv::Column<const float*> col(cr, kw.data(), src);
      CHECK(col.size() == (c.cout / c.group) * c.kh * c.kw, "column size");
      std::vector<std::pair<int, float>> got;
      for(int e = 0; e < col.size(); ++e) {
        int target = -1;
        const float wt = col.term(e, target);
        CHECK(target >= 0 && target < size, "column %d: term %d has the target %d", src, e, target);
        if(wt != 0.0f) { got.push_back({target, wt}); }
      }
      CHECK(got == cols[src], "column %d: %zu terms instead of the %zu of the rows (or not in the same order)", src, got.size(), cols[src].size());
    }
    ++done;
  }
  // Reshape.
  std::vector<int64_t> out;
  CHECK(jet::conv::reshape({1, 3072}, {-1, 3, 32, 32}, out) && out == std::vector<int64_t>({1, 3, 32, 32}), "reshape -1");
  CHECK(jet::conv::reshape({1, 3, 32, 32}, {0, -1}, out) && out == std::vector<int64_t>({1, 3072}), "reshape 0 -1");
  CHECK(!jet::conv::reshape({1, 10}, {3, -1}, out), "reshape invalid");
  CHECK(!jet::conv::reshape({1, 10}, {-1, -1}, out), "reshape two -1");
  printf("A. terms: %d convolutions checked\n", done);
}

// --------------------------------------------------------------- B. twins -----------------
struct Twins { Net dense, conv; int c0 = 1, h0 = 1, w0 = 1; };

/** Adds the convolution `c` (finished) of the layer `src` to both twins: a dense layer of its matrix, and a
 * convolution. */
static int add_conv_twins(Twins& T, int src, const jet::conv::Conv2d& c, const std::vector<float>& kw,
  const std::vector<float>& b, bool relu)
{
  const int size = (int)jet::conv::num_outputs(c);
  const std::vector<float> wd = dense_matrix(c, kw);
  Net& D = T.dense;
  D.layers.push_back(LayerInfo{KIND_AFFINE, D.num_neurons, size, src, -1, (int)D.weights.size(), (int)D.biases.size(), relu ? 1 : 0});
  D.weights.insert(D.weights.end(), wd.begin(), wd.end());
  D.biases.insert(D.biases.end(), b.begin(), b.end());
  D.num_neurons += size;
  add_conv(T.conv, src, c, kw, b, relu);
  return (int)D.layers.size() - 1;
}

/** Adds the same dense (`KIND_AFFINE`, `wd` column-major), scale or residual layer to both twins. */
static int add_other(Twins& T, int kind, int src0, int src1, bool relu, const std::vector<float>& s, const std::vector<float>& t) {
  for(Net* net : {&T.dense, &T.conv}) {
    const int size = kind == KIND_AFFINE ? (int)t.size() : net->layers[src0].size;
    LayerInfo L{kind, net->num_neurons, size, src0, src1, (int)net->weights.size(), (int)net->biases.size(), relu ? 1 : 0};
    if(kind == KIND_SCALE || kind == KIND_AFFINE) {
      net->weights.insert(net->weights.end(), s.begin(), s.end());
      net->biases.insert(net->biases.end(), t.begin(), t.end());
    }
    net->layers.push_back(L);
    net->num_neurons += size;
  }
  return (int)T.dense.layers.size() - 1;
}

/** A random network of convolutions (strides, pads, dilations, groups, zeros in the kernels), sometimes
 * after a scale of the inputs, sometimes with a residual `Add` of two convolutions, and a dense output. */
static Twins make_twins(std::mt19937& rng) {
  Twins T;
  std::normal_distribution<double> nd(0.0, 1.0), nb(0.0, 0.2);
  std::uniform_real_distribution<double> u01(0.0, 1.0);
  T.c0 = 1 + (int)(rng() % 2); T.h0 = 3 + (int)(rng() % 3); T.w0 = 3 + (int)(rng() % 3);
  const int n0 = T.c0 * T.h0 * T.w0;
  for(Net* net : {&T.dense, &T.conv}) {
    net->layers.push_back(LayerInfo{KIND_INPUT, 0, n0, -1, -1, 0, 0, 0});
    net->num_neurons = n0;
  }
  int prev = 0;
  if(rng() % 3 == 0) {  // a scale of the inputs (`cora_2024`), a virtual layer of the symbolic pass
    std::vector<float> s(n0), t(n0);
    for(int k = 0; k < n0; ++k) { s[k] = (float)(0.5 + u01(rng)); t[k] = (float)nb(rng); }
    prev = add_other(T, KIND_SCALE, 0, -1, false, s, t);
  }
  int c = T.c0, h = T.h0, w = T.w0;
  const int depth = 1 + (int)(rng() % 3);
  for(int d = 0; d < depth; ++d) {
    jet::conv::Conv2d cv = random_conv(rng, c, h, w);
    if(!jet::conv::finish(cv)) {
      cv.sh = cv.sw = 1; cv.pt = cv.pl = cv.pb = cv.pr = 1; cv.dh = cv.dw = 1;
      jet::conv::finish(cv);
    }
    std::vector<float> kw((size_t)jet::conv::kernel_size(cv));
    for(auto& v : kw) { v = (rng() % 6 == 0) ? 0.0f : (float)(nd(rng) / std::sqrt((double)(cv.cin / cv.group) * cv.kh * cv.kw)); }
    std::vector<float> b((size_t)jet::conv::num_outputs(cv));
    for(auto& v : b) { v = (float)nb(rng); }
    const int conv_layer = add_conv_twins(T, prev, cv, kw, b, true);
    prev = conv_layer;
    c = cv.cout; h = cv.ho; w = cv.wo;
    if(rng() % 3 == 0) {
      /** A residual block: a convolution that keeps the shape (3x3, pads 1, stride 1), added to its operand. */
      jet::conv::Conv2d same;
      same.cin = c; same.h = h; same.w = w; same.cout = c; same.kh = same.kw = 3; same.pt = same.pl = same.pb = same.pr = 1;
      jet::conv::finish(same);
      std::vector<float> k2((size_t)jet::conv::kernel_size(same)), b2((size_t)jet::conv::num_outputs(same));
      for(auto& v : k2) { v = (float)(nd(rng) / std::sqrt(9.0 * c)); }
      for(auto& v : b2) { v = (float)nb(rng); }
      const int r = add_conv_twins(T, prev, same, k2, b2, false);
      prev = add_other(T, KIND_ADD, r, conv_layer, rng() % 2 == 0, {}, {});
    }
  }
  const int n_out = 2 + (int)(rng() % 2);
  const int fan = T.dense.layers[prev].size;
  std::vector<float> wd((size_t)fan * n_out), b(n_out);
  for(auto& v : wd) { v = (u01(rng) < 0.3) ? 0.0f : (float)(nd(rng) / std::sqrt((double)fan)); }
  for(auto& v : b) { v = (float)nb(rng); }
  const int o = add_other(T, KIND_AFFINE, prev, -1, false, wd, b);
  T.dense.output_layer = T.conv.output_layer = o;
  return T;
}

static bool same_bits(float a, float b) { return std::memcmp(&a, &b, sizeof(float)) == 0; }

static bool same_store(const NStore& a, const NStore& b, int n, std::string& where) {
  if(a.is_bot() || b.is_bot()) {
    if(a.is_bot() != b.is_bot()) { where = "bot"; return false; }
    return true;
  }
  for(int i = 0; i < n; ++i) {
    if(!same_bits(a[i].lb().value(), b[i].lb().value()) || !same_bits(a[i].ub().value(), b[i].ub().value())) {
      char buf[160];
      std::snprintf(buf, sizeof(buf), "neuron %d: [%.9g, %.9g] vs [%.9g, %.9g]", i, (double)a[i].lb().value(),
        (double)a[i].ub().value(), (double)b[i].lb().value(), (double)b[i].ub().value());
      where = buf;
      return false;
    }
  }
  return true;
}

struct Config {
  const char* name;
  bool sym = false, clip_hidden = false, forward_only = false, interval_forward = false, fwd_bwd = false;
  int backward = 0;
  bool bwd_clip = false, bwd_et = false;
};

static void run(const Net& net, const Prop& prop, const Config& cf, NStore& st) {
  Propagator P(net, prop, cf.sym, cf.clip_hidden, cf.forward_only, cf.interval_forward);
  P.interval_forward_backward = cf.fwd_bwd;
  P.backward = cf.backward;
  P.bwd.clip = cf.bwd_clip;
  P.bwd.et = cf.bwd_et;
  P.bwd.rows = 4;
  P.max_rounds = 3;
  std::fesetround(FE_TONEAREST);
  if(cf.backward != 0) {
    NStore root(st);
    P.set_root(root);
    std::fesetround(FE_TONEAREST);
  }
  P(st);
  std::fesetround(FE_TONEAREST);
}

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 100;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  std::mt19937 rng(seed);
  test_terms(rng, 4 * instances);

  const Config configs[] = {
    {"interval fixpoint"},
    {"interval forward only", false, false, true, false, false},
    {"interval forward_backward", false, false, false, false, true},
    {"symbolic", true},
    {"symbolic + clip_hidden", true, true},
    {"backward spec", false, false, false, false, false, 1},
    {"backward all + clip + et", false, false, false, false, false, 2, true, true},
    {"symbolic + backward all", true, false, false, false, false, 2, true, false},
  };
  int compared = 0, points_checked = 0, nonbot = 0, conv_layers = 0;
#ifdef JET_WITH_SCIP
  int scip_same = 0;
#endif
  for(int t = 0; t < instances; ++t) {
    Twins T = make_twins(rng);
    const Net& D = T.dense;
    const Net& S = T.conv;
    for(const auto& L : S.layers) { conv_layers += L.kind == KIND_CONV ? 1 : 0; }
    const int n0 = D.num_inputs();
    const int ob = D.layers[D.output_layer].base, no = D.layers[D.output_layer].size;
    std::uniform_real_distribution<double> u01(0.0, 1.0);
    // The box and the property: an output above a quantile of samples, sometimes a comparison.
    std::vector<double> lo(n0), hi(n0);
    for(int k = 0; k < n0; ++k) { const double m = u01(rng) * 2 - 1, r = 0.05 + 0.5 * u01(rng); lo[k] = (float)(m - r); hi[k] = (float)(m + r); }
    std::vector<std::vector<double>> pts;
    for(int p = 0; p < 300; ++p) {
      std::vector<double> x(n0);
      for(int k = 0; k < n0; ++k) { x[k] = lo[k] + u01(rng) * (hi[k] - lo[k]); }
      pts.push_back(x);
    }
    const int o = ob + (int)(rng() % no);
    std::vector<double> ov;
    for(auto& x : pts) { ov.push_back(eval(D, x)[o]); }
    std::sort(ov.begin(), ov.end());
    const float out_lb = (float)ov[(size_t)(0.7 * (ov.size() - 1))];
    Prop prop;
    if(rng() % 2 == 0) { prop.leqs.push_back(NeuronLeq{ob, ob + 1, (float)(u01(rng) - 0.5)}); }
    for(const Config& cf : configs) {
      NStore sd(AType{0}, D.num_neurons), ss(AType{0}, S.num_neurons);
      for(NStore* st : {&sd, &ss}) {
        for(int k = 0; k < n0; ++k) { st->embed(k, local_itv(LB2((float)lo[k]), UB2((float)hi[k]))); }
        st->embed(o, local_itv(LB2(out_lb), UB2::top()));
      }
      run(D, prop, cf, sd);
      run(S, prop, cf, ss);
      std::string where;
      CHECK(same_store(sd, ss, D.num_neurons, where), "instance %d: %s: %s", t, cf.name, where.c_str());
      ++compared;
      if(!ss.is_bot()) { ++nonbot; }
      // C. No sampled point of the property is cut off.
      for(auto& x : pts) {
        const std::vector<double> v = eval(D, x);
        bool in_prop = v[o] >= out_lb;
        for(const auto& q : prop.leqs) { in_prop = in_prop && v[q.x] - v[q.y] <= q.k; }
        if(!in_prop) { continue; }
        ++points_checked;
        CHECK(!ss.is_bot(), "instance %d: %s: a point of the property but the store is empty", t, cf.name);
        if(ss.is_bot()) { break; }
        for(int i = 0; i < S.num_neurons; ++i) {
          const double tol = 1e-5 * (1.0 + std::fabs(v[i]));
          if(v[i] < (double)ss[i].lb().value() - tol || v[i] > (double)ss[i].ub().value() + tol) {
            CHECK(false, "instance %d: %s: neuron %d = %.9g outside [%.9g, %.9g]", t, cf.name, i, v[i],
              (double)ss[i].lb().value(), (double)ss[i].ub().value());
            break;
          }
        }
      }
    }
    // candidates::evaluate on a point.
    {
      std::vector<double> ld(D.num_neurons), hd(D.num_neurons), ls(S.num_neurons), hs(S.num_neurons);
      for(int k = 0; k < n0; ++k) { ld[k] = hd[k] = ls[k] = hs[k] = (float)(lo[k] + u01(rng) * (hi[k] - lo[k])); }
      SeqGroup g;
      jet::candidates::evaluate(g, D, ld.data(), hd.data());
      jet::candidates::evaluate(g, S, ls.data(), hs.data());
      std::fesetround(FE_TONEAREST);
      bool same = true;
      for(int i = 0; i < D.num_neurons; ++i) { same = same && ld[i] == ls[i] && hd[i] == hs[i]; }
      CHECK(same, "instance %d: candidates::evaluate differs", t);
    }
#ifdef JET_WITH_SCIP
    {
      jet::scip_under::Region region;
      region.lb.assign(D.num_neurons, -INFINITY);
      region.ub.assign(D.num_neurons, INFINITY);
      for(int k = 0; k < n0; ++k) { region.lb[k] = (float)lo[k]; region.ub[k] = (float)hi[k]; }
      region.lb[o] = out_lb;
      for(const auto& q : prop.leqs) { region.leqs.push_back(jet::scip_under::Leq{q.x, q.y, (double)q.k}); }
      NStore st(AType{0}, D.num_neurons);
      for(int k = 0; k < n0; ++k) { st.embed(k, local_itv(LB2((float)lo[k]), UB2((float)hi[k]))); }
      interval_fixpoint(D, Prop{}, st);
      std::fesetround(FE_TONEAREST);
      std::vector<float> nlb(D.num_neurons), nub(D.num_neurons);
      for(int i = 0; i < D.num_neurons; ++i) { nlb[i] = st[i].lb().value(); nub[i] = st[i].ub().value(); }
      jet::scip_under::Options opt;
      opt.time_limit = 30;
      std::atomic<bool> no{false};
      const auto rd = jet::scip_under::solve_node(D, region, nlb.data(), nub.data(), opt, no);
      const auto rs = jet::scip_under::solve_node(S, region, nlb.data(), nub.data(), opt, no);
      CHECK(rd.status == rs.status && rd.binaries == rs.binaries, "instance %d: SCIP %s on dense, %s on conv", t,
        jet::scip_under::name_of_status(rd.status), jet::scip_under::name_of_status(rs.status));
      CHECK(rs.status != jet::scip_under::FAILED && rs.status != jet::scip_under::UNSUPPORTED, "instance %d: SCIP %s", t,
        jet::scip_under::name_of_status(rs.status));
      scip_same += rd.status == rs.status ? 1 : 0;
    }
#endif
  }
  printf("B. %d comparisons of the twins (%d with a nonempty store, %d convolutions in total)\n", compared, nonbot, conv_layers);
  printf("C. %d points of the property checked inside the stores\n", points_checked);
#ifdef JET_WITH_SCIP
  printf("D. SCIP: %d/%d instances with the same answer\n", scip_same, instances);
#endif
  if(failures == 0) { printf("all checks passed\n"); return 0; }
  printf("%d failures\n", failures);
  return 1;
}
