// Copyright 2026 Yi-Nung Tsao
//
// Host test of the sparse affine layers of `-arch jet` (`KIND_SPARSE`, `LAYER_SPARSE`): the lowering of
// a `Conv` (`include/jet_conv.hpp`) and the propagators on such layers.
//
//   A. The lowering. On random 2D convolutions (channels, kernels, strides, pads, dilations, groups), the
//      rows of `conv::lower` evaluated in `double` give the convolution computed from its definition;
//      the sources of each row are increasing; `conv::reshape` follows the rules of ONNX `Reshape`.
//   B. Dense and sparse twins. A network whose affine layers have many zero weights (random, or the
//      lowering of convolutions) is built twice: with dense layers (`KIND_AFFINE`, zeros stored) and
//      with sparse layers (`KIND_SPARSE`, only the nonzero weights, columns from
//      `symbolic::build_sparse_columns`). On random input boxes and properties, every propagator gives
//      the same store, bit for bit: the interval fixpoint (`affine_v2::deduce_indexed`, forward and
//      backward projections, and forward only), the sweeps of `-jet_interval_prop forward_backward`,
//      the symbolic pass (with and without `-jet_sym_clip_hidden`), the backward contractor (`spec`, `all`,
//      with `-jet_bwd_clip` and `-jet_bwd_et`); and `candidates::evaluate` gives the same intervals.
//   C. Soundness on convolutional networks: the propagations of B contain the evaluation in `double` of
//      sampled points of the box that satisfy the property (none is cut off).
//   D. With `JET_WITH_SCIP`: `scip_under::solve_node` gives the same answer on both twins.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O2 -frounding-math -pthread -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/sparse_layer_test.cpp -o sparse_layer_test
//   ./sparse_layer_test [instances=100] [seed=1]
// (add -DJET_WITH_SCIP -I$SCIP/include ... -L$SCIP/lib -lscip for D).

#include "search_replay_common.hpp"
#include "jet_conv.hpp"
#ifdef JET_WITH_SCIP
#include "jet_scip.hpp"
#endif
#include <cstring>
#include <string>

using jet::symbolic::KIND_INPUT;
using jet::symbolic::KIND_AFFINE;
using jet::symbolic::KIND_SPARSE;
using jet::symbolic::KIND_ADD;
using jet::symbolic::KIND_SCALE;

static int failures = 0;
#define CHECK(cond, ...) do { if(!(cond)) { ++failures; if(failures <= 30) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } } while(0)

// --------------------------------------------------------------- A. the lowering ----------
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

static jet::conv::Conv2d random_conv(std::mt19937& rng, int cin, int h, int w) {
  jet::conv::Conv2d c;
  std::uniform_int_distribution<int> k(1, 3), st(1, 2), pd(0, 1), dl(1, 2);
  c.cin = cin; c.h = h; c.w = w;
  c.group = (cin % 2 == 0 && rng() % 4 == 0) ? 2 : 1;
  c.cout = c.group * (1 + (int)(rng() % 3));
  c.kh = k(rng); c.kw = k(rng); c.sh = st(rng); c.sw = st(rng);
  c.pt = pd(rng); c.pl = pd(rng); c.pb = pd(rng); c.pr = pd(rng);
  c.dh = (rng() % 4 == 0) ? dl(rng) : 1; c.dw = (rng() % 4 == 0) ? dl(rng) : 1;
  return c;
}

static void test_lowering(std::mt19937& rng, int instances) {
  int done = 0;
  for(int t = 0; t < instances; ++t) {
    const int cin = 1 + (int)(rng() % 4), h = 2 + (int)(rng() % 6), w = 2 + (int)(rng() % 6);
    jet::conv::Conv2d c = random_conv(rng, cin, h, w);
    int ho, wo;
    if(!jet::conv::output_shape(c, ho, wo)) { continue; }
    std::vector<float> kw((size_t)c.cout * (c.cin / c.group) * c.kh * c.kw);
    std::normal_distribution<double> nd(0.0, 1.0);
    for(auto& v : kw) { v = (rng() % 5 == 0) ? 0.0f : (float)nd(rng); }
    std::vector<int> row, col;
    std::vector<float> val;
    row.push_back(-7);  // the rows are appended after what is there
    const int64_t nnz = jet::conv::lower(c, kw, row, col, val);
    CHECK((int)row.size() == 1 + c.cout * ho * wo + 1, "lowering: %zu offsets for %d rows", row.size(), c.cout * ho * wo);
    CHECK(nnz == (int64_t)col.size(), "lowering: nnz");
    std::vector<double> x((size_t)cin * h * w);
    for(auto& v : x) { v = nd(rng); }
    for(int o = 0; o < c.cout; ++o) {
      for(int y = 0; y < ho; ++y) {
        for(int xx = 0; xx < wo; ++xx) {
          const int j = (o * ho + y) * wo + xx;
          double s = 0.0;
          for(int e = row[1 + j]; e < row[2 + j]; ++e) {
            s += (double)val[e] * x[col[e]];
            if(e > row[1 + j]) { CHECK(col[e] > col[e - 1], "lowering: sources not increasing"); }
            CHECK(val[e] != 0.0f, "lowering: a zero weight is stored");
          }
          const double d = direct_conv(c, kw, x, o, y, xx);
          CHECK(std::fabs(s - d) <= 1e-9 * (1.0 + std::fabs(d)), "lowering: row %d gives %g instead of %g", j, s, d);
        }
      }
    }
    ++done;
  }
  // Reshape.
  std::vector<int64_t> out;
  CHECK(jet::conv::reshape({1, 3072}, {-1, 3, 32, 32}, out) && out == std::vector<int64_t>({1, 3, 32, 32}), "reshape -1");
  CHECK(jet::conv::reshape({1, 3, 32, 32}, {0, -1}, out) && out == std::vector<int64_t>({1, 3072}), "reshape 0 -1");
  CHECK(!jet::conv::reshape({1, 10}, {3, -1}, out), "reshape invalid");
  CHECK(!jet::conv::reshape({1, 10}, {-1, -1}, out), "reshape two -1");
  printf("A. lowering: %d convolutions checked\n", done);
}

// --------------------------------------------------------------- B. twins -----------------
struct Twins { Net dense, sparse; int c0 = 1, h0 = 1, w0 = 1; };

/** Adds an affine layer to both twins from a dense matrix `wd[c * size + j]` (column-major). */
static int add_affine(Twins& T, int src, int size, const std::vector<float>& wd, const std::vector<float>& b, bool relu) {
  for(Net* net : {&T.dense, &T.sparse}) {
    const bool sparse = net == &T.sparse;
    LayerInfo L{sparse ? KIND_SPARSE : KIND_AFFINE, net->num_neurons, size, src, -1, 0, (int)net->biases.size(), relu ? 1 : 0};
    const int fan = net->layers[src].size;
    if(sparse) {
      L.weight_base = (int)net->sp_row.size();
      for(int j = 0; j < size; ++j) {
        net->sp_row.push_back((int)net->sp_col.size());
        for(int c = 0; c < fan; ++c) {
          const float w = wd[(size_t)c * size + j];
          if(w != 0.0f) { net->sp_col.push_back(c); net->sp_val.push_back(w); }
        }
      }
      net->sp_row.push_back((int)net->sp_col.size());
    }
    else {
      L.weight_base = (int)net->weights.size();
      net->weights.insert(net->weights.end(), wd.begin(), wd.end());
    }
    net->biases.insert(net->biases.end(), b.begin(), b.end());
    net->layers.push_back(L);
    net->num_neurons += size;
  }
  return (int)T.dense.layers.size() - 1;
}

static int add_other(Twins& T, int kind, int src0, int src1, bool relu, const std::vector<float>& s, const std::vector<float>& t) {
  for(Net* net : {&T.dense, &T.sparse}) {
    const int size = net->layers[src0].size;
    LayerInfo L{kind, net->num_neurons, size, src0, src1, (int)net->weights.size(), (int)net->biases.size(), relu ? 1 : 0};
    if(kind == KIND_SCALE) {
      net->weights.insert(net->weights.end(), s.begin(), s.end());
      net->biases.insert(net->biases.end(), t.begin(), t.end());
    }
    net->layers.push_back(L);
    net->num_neurons += size;
  }
  return (int)T.dense.layers.size() - 1;
}

/** A dense matrix (column-major) from the lowering of a convolution. */
static std::vector<float> conv_matrix(const jet::conv::Conv2d& c, const std::vector<float>& kw, int& size) {
  int ho, wo;
  jet::conv::output_shape(c, ho, wo);
  size = c.cout * ho * wo;
  std::vector<int> row, col;
  std::vector<float> val;
  jet::conv::lower(c, kw, row, col, val);
  const int fan = c.cin * c.h * c.w;
  std::vector<float> wd((size_t)fan * size, 0.0f);
  for(int j = 0; j < size; ++j) {
    for(int e = row[j]; e < row[j + 1]; ++e) { wd[(size_t)col[e] * size + j] = val[e]; }
  }
  return wd;
}

/** A random network with convolutions (`conv`) or with randomly sparse affine layers. */
static Twins make_twins(std::mt19937& rng, bool conv) {
  Twins T;
  std::normal_distribution<double> nd(0.0, 1.0), nb(0.0, 0.2);
  std::uniform_real_distribution<double> u01(0.0, 1.0);
  T.c0 = 1 + (int)(rng() % 2); T.h0 = 3 + (int)(rng() % 3); T.w0 = 3 + (int)(rng() % 3);
  const int n0 = T.c0 * T.h0 * T.w0;
  for(Net* net : {&T.dense, &T.sparse}) {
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
  int skip = -1;
  for(int d = 0; d < depth; ++d) {
    int size = 0;
    std::vector<float> wd;
    if(conv) {
      jet::conv::Conv2d cv = random_conv(rng, c, h, w);
      cv.group = 1; cv.cout = 2 + (int)(rng() % 2);
      int ho, wo;
      if(!jet::conv::output_shape(cv, ho, wo) || ho * wo < 1) { cv.sh = cv.sw = 1; cv.pt = cv.pl = cv.pb = cv.pr = 1; cv.dh = cv.dw = 1; jet::conv::output_shape(cv, ho, wo); }
      std::vector<float> kw((size_t)cv.cout * cv.cin * cv.kh * cv.kw);
      for(auto& v : kw) { v = (float)(nd(rng) / std::sqrt((double)cv.cin * cv.kh * cv.kw)); }
      wd = conv_matrix(cv, kw, size);
      c = cv.cout; h = ho; w = wo;
    }
    else {
      size = 3 + (int)(rng() % 5);
      const int fan = T.dense.layers[prev].size;
      wd.assign((size_t)fan * size, 0.0f);
      for(auto& v : wd) { v = (u01(rng) < 0.6) ? 0.0f : (float)(nd(rng) / std::sqrt((double)fan * 0.4)); }
    }
    std::vector<float> b(size);
    for(auto& v : b) { v = (float)nb(rng); }
    prev = add_affine(T, prev, size, wd, b, true);
    if(d == 0) { skip = prev; }
    if(d == 1 && !conv && T.dense.layers[skip].size == size && rng() % 2 == 0) {
      prev = add_other(T, KIND_ADD, prev, skip, rng() % 2 == 0, {}, {});
    }
  }
  const int n_out = 2 + (int)(rng() % 2);
  const int fan = T.dense.layers[prev].size;
  std::vector<float> wd((size_t)fan * n_out), b(n_out);
  for(auto& v : wd) { v = (u01(rng) < 0.3) ? 0.0f : (float)(nd(rng) / std::sqrt((double)fan)); }
  for(auto& v : b) { v = (float)nb(rng); }
  // The output layer is dense in both twins half of the time.
  if(rng() % 2 == 0) {
    const int o = add_affine(T, prev, n_out, wd, b, false);
    T.dense.output_layer = T.sparse.output_layer = o;
  }
  else {
    for(Net* net : {&T.dense, &T.sparse}) {
      net->layers.push_back(LayerInfo{KIND_AFFINE, net->num_neurons, n_out, prev, -1, (int)net->weights.size(), (int)net->biases.size(), 0});
      net->weights.insert(net->weights.end(), wd.begin(), wd.end());
      net->biases.insert(net->biases.end(), b.begin(), b.end());
      net->num_neurons += n_out;
      net->output_layer = (int)net->layers.size() - 1;
    }
  }
  T.dense.finish_sparse();
  T.sparse.finish_sparse();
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
  test_lowering(rng, 4 * instances);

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
  int compared = 0, points_checked = 0, nonbot = 0, sparse_layers = 0;
#ifdef JET_WITH_SCIP
  int scip_same = 0;
#endif
  for(int t = 0; t < instances; ++t) {
    const bool conv = t % 2 == 0;
    Twins T = make_twins(rng, conv);
    const Net& D = T.dense;
    const Net& S = T.sparse;
    for(const auto& L : S.layers) { sparse_layers += L.kind == KIND_SPARSE ? 1 : 0; }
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
      CHECK(same_store(sd, ss, D.num_neurons, where), "instance %d (%s): %s: %s", t, conv ? "conv" : "random", cf.name, where.c_str());
      ++compared;
      if(!ss.is_bot()) { ++nonbot; }
      // C. No sampled point of the property is cut off.
      for(auto& x : pts) {
        const std::vector<double> v = eval(S, x);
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
      CHECK(rd.status == rs.status && rd.binaries == rs.binaries, "instance %d: SCIP %s on dense, %s on sparse", t,
        jet::scip_under::name_of_status(rd.status), jet::scip_under::name_of_status(rs.status));
      CHECK(rs.status != jet::scip_under::FAILED && rs.status != jet::scip_under::UNSUPPORTED, "instance %d: SCIP %s", t,
        jet::scip_under::name_of_status(rs.status));
      scip_same += rd.status == rs.status ? 1 : 0;
    }
#endif
  }
  printf("B. %d comparisons of the twins (%d with a nonempty store, %d sparse layers in total)\n", compared, nonbot, sparse_layers);
  printf("C. %d points of the property checked inside the stores\n", points_checked);
#ifdef JET_WITH_SCIP
  printf("D. SCIP: %d/%d instances with the same answer\n", scip_same, instances);
#endif
  if(failures == 0) { printf("all checks passed\n"); return 0; }
  printf("%d failures\n", failures);
  return 1;
}
