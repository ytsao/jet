// Copyright 2026 Yi-Nung Tsao
//
// End-to-end host test of `-arch fbarebones`: the fixpoint of the PIR bytecodes, `-pir_fdeduce v2`
// (`PIR::fdeduce_v2` of lala-pc) and `-split_on relu` (`include/relu_split.hpp`). No kernel is
// launched, so it also runs without a GPU.
//
// With the real ONNX/vnnlib parsers of lala-parsing, the real preprocessing (`CP<FItv>::preprocess`)
// and the real PIR bytecodes, it
//   1. on random sub-boxes of the input box, runs the fixpoint of the bytecodes (`fdeduce`); samples
//      points of the sub-box, keeps those that are solutions of the model (all its bytecodes and root
//      domains hold, with a margin), and checks that every variable of the store contains its value at
//      those points, and that no sub-box proved empty has such a point (soundness);
//   2. runs every fixpoint above with `PIR::fdeduce` and with `PIR::fdeduce_v2` (`-pir_fdeduce v2`),
//      and checks that they give bitwise the same store in the same number of passes; it reports how
//      many of the products are by a constant (the ones `fdeduce_v2` computes with less arithmetic);
//   3. `-split_on relu`: reports the ReLUs found in the bytecodes (`relu_pre_activations`) and replays
//      the search (`relu_split.hpp`: `p` split at 0; at a leaf, `-relu_leaf input`, the input split down
//      to epsilon then the middle of the box, or `-relu_leaf point`, the inputs fixed to points with the
//      value order: `split`, all at their middle, or `mid_split` and `mid_lb_split`, one input at a time
//      chosen by `anti_first_fail`) as a depth-first search on sub-boxes: no sub-box with a solution may
//      be answered `unsat`, and the point of a `sat` leaf must be a solution.
// The inputs of the network are the variables of the first search strategy of the model, the ones the
// solver splits on with `-split_on input`.
//
// Usage: fbarebones_host_test -arch fbarebones -disable_simplify -onnx_path net.onnx -vnnlib_path prop.vnnlib
// Environment: TEST_BOXES (300), TEST_SAMPLES (400), TEST_SEED (1), TEST_FP_CAP (300 passes of the
//   fixpoint of the bytecodes), TEST_RELU_BOXES (20 sub-boxes for 3., 0 to skip it), TEST_RELU_NODES
//   (3000 nodes per sub-box), TEST_RELU_VERBOSE (print the answer of every sub-box of 3.).
// `tests/fbarebones_host_models.py` generates small networks to run it on.
//
// Build: the host part of `src/turbo.cpp`, with clang as the host compiler and `-frounding-math`.
// The fixpoints of this test run `PIR::fdeduce` on the CPU, whose directed roundings (cuda-battery:
// `fesetround`, then the operation) need a compiler honouring the rounding mode: gcc does not, even
// with `-frounding-math` (GCC bug 34678), it merges `mul_down(a, b)` and `mul_up(a, b)` at `-O2`, and
// the test would then report unsound bounds that come from the compiler. The test stops if it detects
// it. With nvcc:
//   nvcc -ccbin clang++ -std=c++20 -O1 -x cu -Xcompiler -frounding-math -DWITH_NNV
//     -DCUDA_THREADS_PER_BLOCK=256 -DTURBO_ITV_BITS=32 -DDISABLE_FULL_GPU_SOLVING -DDISABLE_HYBRID_GPU_SOLVING
//     -Iinclude <lala include dirs> tests/fbarebones_host_test.cu src/config.cpp <onnx.proto3.pb.cc>
//     -lprotobuf -o fbarebones_host_test
// It was run with clang (`clang++ -x cuda --cuda-host-only -frounding-math`), linked with stubs of the
// few CUDA runtime functions it references (`tests/cuda_host_stubs.cpp`).

#include "fbarebones_dive_and_solve.hpp"
#include <cfenv>
#include <random>
#include <map>
#include <functional>

/** Whether the directed roundings of cuda-battery work on the CPU with this compiler (see above). */
static bool host_rounding_ok() {
  volatile float va = 0.1f, vb = 3.0f;  // volatile: not folded at compile time
  const float a = va, b = vb;
  const float lo = battery::mul_down<float>(a, b), hi = battery::mul_up<float>(a, b);
  const float s_lo = battery::add_down<float>(a, b), s_hi = battery::add_up<float>(a, b);
  return lo < hi && s_lo < s_hi;  // neither 0.1f * 3 nor 0.1f + 3 is a float
}

static int env_int(const char* name, int def) {
  const char* v = std::getenv(name);
  return v ? std::atoi(v) : def;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if(!host_rounding_ok()) {
    printf("ERROR: the directed roundings of cuda-battery do not work on the CPU with this compiler (GCC bug 34678): build with clang.\n");
    return 2;
  }
  auto config = parse_args(argc, argv);
  CP<FItv> cp(config);
  cp.preprocess();
  if(cp.iprop->is_bot()) {
    printf("RESULT the preprocessing proved the model empty\n");
    return 0;
  }
  auto& store = *cp.store;
  auto& iprop = *cp.iprop;
  const auto aty = store.aty();
  const int nv = store.vars();
  if(cp.split->strategies_().size() == 0) {
    printf("RESULT no search strategy: nothing to test\n");
    return 0;
  }
  /** The inputs of the network: the variables of the first search strategy. */
  std::vector<int> input;
  const auto& strategy_vars = cp.split->strategies_()[0].vars;
  for(int k = 0; k < (int)strategy_vars.size(); ++k) { input.push_back(strategy_vars[k].vid()); }
  const int n0 = static_cast<int>(input.size());
  printf("RESULT model: inputs=%d vars=%d bytecodes=%d\n", n0, nv, iprop.num_deductions());
  {
    std::map<std::string, int> ops;
    for(int i = 0; i < iprop.num_deductions(); ++i) { ops[string_of_sig(iprop.load_deduce(i).op)]++; }
    printf("  ops:");
    for(auto& [k, v] : ops) { printf(" %s:%d", k.c_str(), v); }
    printf("\n");
  }

  /** The root store, and the constants of the model: the variables other than the inputs with a
   * single value at the root (every solution has this value). */
  VStore<FItv, battery::standard_allocator> root(store);
  std::vector<char> is_input(nv, 0);
  for(int k = 0; k < n0; ++k) { is_input[input[k]] = 1; }
  std::vector<char> is_constant(nv, 0);
  std::vector<double> value(nv, 0.0);
  for(int v = 0; v < nv; ++v) {
    const auto& d = root[v];
    if(!is_input[v] && !d.lb().is_top() && !d.ub().is_top() && d.lb().value() == d.ub().value()) {
      is_constant[v] = 1; value[v] = d.lb().value();
    }
  }

  /** 1 if the input `x` gives a solution of the model, 0 if not, -1 if too close to tell; `val`
   * receives the values of the variables. */
  auto classify = [&](const std::vector<double>& x, std::vector<double>& val) {
    std::vector<char> known(nv, 0);
    val.assign(nv, 0.0);
    for(int v = 0; v < nv; ++v) { if(is_constant[v]) { val[v] = value[v]; known[v] = 1; } }
    for(int k = 0; k < n0; ++k) { val[input[k]] = x[k]; known[input[k]] = 1; }
    const double tol = 1e-7;
    bool uncertain = false;
    for(int pass = 0; pass < 10000; ++pass) {
      bool changed = false;
      auto set = [&](int v, double d) { val[v] = d; known[v] = 1; changed = true; };
      for(int i = 0; i < iprop.num_deductions(); ++i) {
        const auto bc = iprop.load_deduce(i);
        const int a = bc.x.vid(), b = bc.y.vid(), c = bc.z.vid();
        const bool ka = known[a], kb = known[b], kc = known[c];
        switch(bc.op) {
          case ADD:
            if(!ka && kb && kc) set(a, val[b] + val[c]);
            else if(ka && !kb && kc) set(b, val[a] - val[c]);
            else if(ka && kb && !kc) set(c, val[a] - val[b]);
            break;
          case MUL: if(!ka && kb && kc) set(a, val[b] * val[c]); break;
          case MIN: if(!ka && kb && kc) set(a, std::min(val[b], val[c])); break;
          case MAX: if(!ka && kb && kc) set(a, std::max(val[b], val[c])); break;
          case LEQ:
            if(!ka && kb && kc) { if(std::fabs(val[b] - val[c]) < tol) uncertain = true; set(a, val[b] <= val[c] ? 1.0 : 0.0); }
            break;
          case EQ:
            if(ka && val[a] == 1.0) { if(kb && !kc) set(c, val[b]); else if(!kb && kc) set(b, val[c]); }
            else if(!ka && kb && kc) { if(std::fabs(val[b] - val[c]) < tol && val[b] != val[c]) uncertain = true; set(a, val[b] == val[c] ? 1.0 : 0.0); }
            break;
          default: break;
        }
      }
      if(!changed) { break; }
    }
    /** Every bytecode and every root domain must hold. */
    for(int i = 0; i < iprop.num_deductions(); ++i) {
      const auto bc = iprop.load_deduce(i);
      const int a = bc.x.vid(), b = bc.y.vid(), c = bc.z.vid();
      if(!known[a] || !known[b] || !known[c]) { return -1; }
      const double A = val[a], Bv = val[b], C = val[c];
      auto near = [&](double p, double q) { return std::fabs(p - q) <= 1e-9 * (1.0 + std::fabs(p) + std::fabs(q)); };
      switch(bc.op) {
        case ADD: if(!near(A, Bv + C)) return 0; break;
        case MUL: if(!near(A, Bv * C)) return 0; break;
        case MIN: if(!near(A, std::min(Bv, C))) return 0; break;
        case MAX: if(!near(A, std::max(Bv, C))) return 0; break;
        case LEQ:
          if(std::fabs(Bv - C) < tol) { uncertain = true; break; }
          if(A != (Bv <= C ? 1.0 : 0.0)) return 0;
          break;
        case EQ:
          if(A == 1.0) { if(!near(Bv, C)) return 0; }
          else if(A == 0.0) { if(near(Bv, C)) uncertain = true; }
          break;
        default: return -1;
      }
    }
    for(int v = 0; v < nv; ++v) {
      const double lb = root[v].lb().value(), ub = root[v].ub().value();
      if(val[v] < lb - tol || val[v] > ub + tol) { return 0; }
      /** On the boundary of a domain (other than the input box, which holds by construction): too
       * close to tell. */
      if(!is_input[v] && lb != ub && ((val[v] != lb && std::fabs(val[v] - lb) < tol) || (val[v] != ub && std::fabs(val[v] - ub) < tol))) {
        uncertain = true;
      }
    }
    return uncertain ? -1 : 1;
  };

  const int fp_cap = env_int("TEST_FP_CAP", 300);
  bool count_v2 = false;
  long fp_passes = 0;
  int fp_capped = 0;
  /** How many executions of `MUL` are products by a constant with bounded operands, the case that
   * `PIR::fdeduce_v2` computes itself (the others are `fdeduce`); counted during the `v2` fixpoints. */
  long v2_mul = 0, v2_mul_const = 0;
  auto count_shortcut = [&](int i) {
    const auto bc = iprop.load_deduce(i);
    if(bc.op != MUL) { return; }
    ++v2_mul;
    const auto& Y0 = store[bc.y.vid()];
    const auto& Z0 = store[bc.z.vid()];
    if(Y0.is_bot() || Z0.is_bot()) { return; }
    const float yl = Y0.lb().value(), yu = Y0.ub().value(), zl = Z0.lb().value(), zu = Z0.ub().value();
    if(!std::isfinite(yl) || !std::isfinite(yu) || !std::isfinite(zl) || !std::isfinite(zu)) { return; }
    if((yl == yu && yl != 0) || (zl == zu && zl != 0)) { ++v2_mul_const; }
  };
  /** The fixpoint of the bytecodes with `fdeduce` (`version = 1`) or `fdeduce_v2` (`version = 2`).
   * \return the number of passes. */
  auto fixpoint = [&](int version) {
    bool changed = true;
    /** The bidirectional bytecodes can converge by a few ulps per pass: we cap the passes, any
     * intermediate state being sound as well. */
    int it = 0;
    for(; changed && !iprop.is_bot() && it < fp_cap; ++it) {
      changed = false;
      for(int i = 0; i < iprop.num_deductions(); ++i) {
        if(version == 2) {
          if(count_v2) { count_shortcut(i); }
          if(iprop.fdeduce_v2(i, cp.config.epsilon)) { changed = true; }
        }
        else if(iprop.fdeduce(i, cp.config.epsilon)) { changed = true; }
      }
    }
    fp_passes += it;
    if(changed && !iprop.is_bot()) { ++fp_capped; }
    return it;
  };
  /** Bitwise equality of two stores (two empty stores are equal). */
  auto same_store = [&](const auto& a, const auto& b) {
    if(a.is_bot() || b.is_bot()) { return a.is_bot() == b.is_bot(); }
    for(int v = 0; v < nv; ++v) {
      const float al = a[v].lb().value(), au = a[v].ub().value(), bl = b[v].lb().value(), bu = b[v].ub().value();
      if(std::memcmp(&al, &bl, sizeof(float)) != 0 || std::memcmp(&au, &bu, sizeof(float)) != 0) { return false; }
    }
    return true;
  };
  int v2_diff = 0, v2_pass_diff = 0;
  double t_v1 = 0.0, t_v2 = 0.0;
  auto now = []() { return std::chrono::steady_clock::now(); };
  auto secs = [](auto a, auto b) { return std::chrono::duration<double>(b - a).count(); };

  const int boxes = env_int("TEST_BOXES", 300);
  const int samples = env_int("TEST_SAMPLES", 400);
  std::mt19937 rng(env_int("TEST_SEED", 1));
  std::uniform_real_distribution<double> U(0.0, 1.0);
  int unsound_plain = 0;
  int bot_plain = 0, unsound = 0, solutions = 0;
  using local_itv = typename FItv::local_type;
  using LB2 = typename local_itv::LB;
  using UB2 = typename local_itv::UB;
  for(int bx = 0; bx < boxes; ++bx) {
    /** A random sub-box of the root input box (the first box is the root box itself). The deductions
     * leave a directed rounding mode, which the casts to `float` below would follow: we reset it, so
     * that the sub-boxes do not depend on the previous ones. */
    std::fesetround(FE_TONEAREST);
    std::vector<double> lo(n0), hi(n0);
    for(int k = 0; k < n0; ++k) {
      const double L = root[input[k]].lb().value(), H = root[input[k]].ub().value();
      if(bx == 0) { lo[k] = L; hi[k] = H; continue; }
      const double w = (H - L) * (0.05 + 0.95 * U(rng));
      const double a = L + (H - L - w) * U(rng);
      lo[k] = static_cast<float>(a);
      hi[k] = std::min(H, static_cast<double>(static_cast<float>(a + w)));
      if(hi[k] < lo[k]) { hi[k] = lo[k]; }
    }
    auto load_box = [&]() {
      root.copy_to(store);
      for(int k = 0; k < n0; ++k) {
        store.embed(input[k], local_itv(LB2(static_cast<float>(lo[k])), UB2(static_cast<float>(hi[k]))));
      }
    };
    /** With `fdeduce`, then with `fdeduce_v2` (bitwise equal). */
    load_box();
    auto t0 = now();
    const int passes_v1 = fixpoint(1);
    t_v1 += secs(t0, now());
    const bool plain_bot = store.is_bot();
    VStore<FItv, battery::standard_allocator> plain_result(store);
    load_box();
    t0 = now();
    const int passes_v2 = fixpoint(2);
    t_v2 += secs(t0, now());
    if(!same_store(plain_result, store)) { ++v2_diff; }
    if(passes_v1 != passes_v2) { ++v2_pass_diff; }
    load_box();
    count_v2 = true;
    fixpoint(2);
    count_v2 = false;
    bot_plain += plain_bot;
    /** Soundness on the solutions of the model in the sub-box. */
    std::vector<double> x(n0), val;
    for(int s = 0; s < samples; ++s) {
      for(int k = 0; k < n0; ++k) {
        x[k] = (s == 0) ? lo[k] : (s == 1 ? hi[k] : lo[k] + (hi[k] - lo[k]) * U(rng));
      }
      if(classify(x, val) != 1) { continue; }
      ++solutions;
      if(plain_bot) {
        if(unsound < 10) { printf("  UNSOUND: box %d proved empty, but has a solution\n", bx); }
        ++unsound;
        break;
      }
      for(int v = 0; v < nv; ++v) {
        const double l = plain_result[v].lb().value(), u = plain_result[v].ub().value();
        const double tol = 1e-9 * (1.0 + std::fabs(val[v]));
        if(val[v] < l - tol || val[v] > u + tol) {
          if(unsound_plain < 10) {
            printf("  UNSOUND: box %d, %s = %.12g outside [%.12g, %.12g]\n", bx, cp.env.name_of(AVar(aty, v)).data(), val[v], l, u);
          }
          ++unsound_plain;
        }
      }
    }
  }
  /** `-split_on relu`: the search of the kernel (`relu_split::branch`), replayed as a depth-first
   * search on the ReLUs found in the bytecodes (`relu_pre_activations`), must not answer `unsat` on a
   * sub-box with a solution, nor give a point that is not a solution. */
  int relu_unsound = 0, relu_bad_points = 0;
  const std::vector<int> found = fbarebones::relu_pre_activations(cp);
  printf("RESULT relu_pre: found=%d\n", (int)found.size());
  const int relu_boxes = found.empty() ? 0 : env_int("TEST_RELU_BOXES", 20);
  if(relu_boxes > 0) {
    using HostStore = VStore<FItv, battery::standard_allocator>;
    const long node_limit = env_int("TEST_RELU_NODES", 3000);
    const bool relu_verbose = env_int("TEST_RELU_VERBOSE", 0) != 0;
    /** `relu_leaf`: `-relu_leaf`; with `RELU_LEAF_INPUT`, the input split (`anti_first_fail`, halves)
     * down to `eps_frac` times the width of the widest input of the sub-box, then `split` (the middle). */
    struct Mode { const char* name; int order; lala::ValueOrder leaf; int relu_leaf; double eps_frac; };
    const Mode modes[] = {{"earliest, input leaves, eps 0.1", RELU_ORDER_EARLIEST, lala::ValueOrder::SPLIT, RELU_LEAF_INPUT, 0.1},
                          {"earliest, point leaves, split", RELU_ORDER_EARLIEST, lala::ValueOrder::SPLIT, RELU_LEAF_POINT, 0},
                          {"widest, point leaves, split", RELU_ORDER_WIDEST, lala::ValueOrder::SPLIT, RELU_LEAF_POINT, 0},
                          {"earliest, point leaves, mid_split", RELU_ORDER_EARLIEST, lala::ValueOrder::MID_SPLIT, RELU_LEAF_POINT, 0},
                          {"earliest, point leaves, mid_lb_split", RELU_ORDER_EARLIEST, lala::ValueOrder::MID_LB_SPLIT, RELU_LEAF_POINT, 0}};
    /** Per sub-box: a mode found a point that `classify` says is a solution, a mode answered unsat (the
     * sub-boxes are the same in every mode). */
    std::vector<char> box_verified_sat(relu_boxes, 0), box_unsat(relu_boxes, 0);
    for(const Mode& M : modes) {
      std::mt19937 rng2(7);
      int last_cls = 0;
      long answers[4] = {0, 0, 0, 0}, nodes = 0;
      for(int bx = 0; bx < relu_boxes; ++bx) {
        std::fesetround(FE_TONEAREST);  // as above
        std::vector<double> lo(n0), hi(n0);
        for(int k = 0; k < n0; ++k) {
          const double L = root[input[k]].lb().value(), H = root[input[k]].ub().value();
          if(bx == 0) { lo[k] = L; hi[k] = H; continue; }
          const double w = (H - L) * (0.02 + 0.3 * U(rng2));
          const double a = L + (H - L - w) * U(rng2);
          lo[k] = static_cast<float>(a);
          hi[k] = std::min(H, static_cast<double>(static_cast<float>(a + w)));
          if(hi[k] < lo[k]) { hi[k] = lo[k]; }
        }
        root.copy_to(store);
        for(int k = 0; k < n0; ++k) {
          store.embed(input[k], local_itv(LB2(static_cast<float>(lo[k])), UB2(static_cast<float>(hi[k]))));
        }
        HostStore start(store);
        long count = 0;
        double max_width = 0;
        for(int k = 0; k < n0; ++k) { max_width = std::max(max_width, hi[k] - lo[k]); }
        const float eps = static_cast<float>(M.eps_frac * max_width);
        /** 0: unsat, 1: sat, 2: unknown, 3: node limit. `under`: an input of the path is fixed. */
        std::function<int(const HostStore&, bool)> dfs = [&](const HostStore& node, bool under) -> int {
          if(++count > node_limit) { return 3; }
          node.copy_to(store);
          fixpoint(1);
          if(store.is_bot()) { return under ? 2 : 0; }
          bool all_points = true;
          for(int k = 0; k < n0; ++k) { all_points = all_points && store[input[k]].lb().value() == store[input[k]].ub().value(); }
          if(all_points) {
            std::vector<double> x(n0), val;
            for(int k = 0; k < n0; ++k) { x[k] = store[input[k]].lb().value(); }
            const int cls = classify(x, val);
            last_cls = cls;
            if(relu_verbose) { printf("    sat point (classify %d):", cls); for(int k = 0; k < n0; ++k) { printf(" %.9g", x[k]); } printf("\n"); }
            if(cls == 0) {
              if(relu_bad_points < 5) { printf("  RELU SPLIT: box %d, the point of a leaf is not a solution\n", bx); }
              ++relu_bad_points;
            }
            return 1;
          }
          const int pos = relu_split::select<float>((int)found.size(), M.order, 0.0f,
            [&](int i, float& l, float& h) { l = store[found[i]].lb().value(); h = store[found[i]].ub().value(); });
          if(pos == (int)found.size() && M.relu_leaf == RELU_LEAF_INPUT) {
            /** A leaf, `-relu_leaf input`: the widest input wider than `eps` is split in two halves; on the
             * epsilon-box, all the inputs at their middle. */
            HostStore leaf(store);
            int widest = n0;
            float w_best = 0;
            for(int k = 0; k < n0; ++k) {
              const float w = leaf[input[k]].width().ub().value();
              if(w > eps && (widest == n0 || w > w_best)) { widest = k; w_best = w; }
            }
            if(widest == n0) {
              for(int k = 0; k < n0; ++k) {
                const float l = leaf[input[k]].lb().value(), h = leaf[input[k]].ub().value();
                if(l != h) {
                  const float mid = battery::midpoint(l, h);
                  leaf.embed(input[k], local_itv(LB2(mid), UB2(mid)));
                }
              }
              return dfs(leaf, true);
            }
            const float l = leaf[input[widest]].lb().value(), h = leaf[input[widest]].ub().value();
            const float mid = battery::midpoint(l, h);
            HostStore a(leaf), b(leaf);
            a.embed(input[widest], local_itv(LB2(l), UB2(mid)));
            b.embed(input[widest], local_itv(LB2(mid), UB2(h)));
            const int ra = dfs(a, under);
            if(ra == 1 || ra == 3) { return ra; }
            const int rb = dfs(b, under);
            if(rb == 1 || rb == 3) { return rb; }
            return (ra == 2 || rb == 2) ? 2 : 0;
          }
          if(pos == (int)found.size()) {
            /** A leaf, `-relu_leaf point`: the inputs at their middle (`split`), or one input
             * (`relu_split::select_input`) at the points of `relu_split::leaf_points`. */
            HostStore leaf(store);
            if(!relu_split::fixes_one_input(M.leaf)) {
              for(int k = 0; k < n0; ++k) {
                const float l = leaf[input[k]].lb().value(), h = leaf[input[k]].ub().value();
                if(l != h) {
                  const float mid = battery::midpoint(l, h);
                  leaf.embed(input[k], local_itv(LB2(mid), UB2(mid)));
                }
              }
              return dfs(leaf, true);
            }
            const int k = relu_split::select_input<float>(n0, lala::VariableOrder::ANTI_FIRST_FAIL,
              [&](int i, float& l, float& h) { l = leaf[input[i]].lb().value(); h = leaf[input[i]].ub().value(); });
            if(k == n0) { return 2; }
            float first, second;
            const int num = relu_split::leaf_points(M.leaf, leaf[input[k]].lb().value(), leaf[input[k]].ub().value(), first, second);
            int r = 0;
            for(int c = 0; c < num; ++c) {
              HostStore child(leaf);
              const float p = c == 0 ? first : second;
              child.embed(input[k], local_itv(LB2(p), UB2(p)));
              const int rc = dfs(child, true);
              if(rc == 1 || rc == 3) { return rc; }
              r = (r == 2 || rc == 2) ? 2 : 0;
            }
            return r;
          }
          const int v = found[pos];
          const float l = store[v].lb().value(), h = store[v].ub().value();
          HostStore after(store);
          HostStore a(after), b(after);
          a.embed(v, local_itv(LB2(l), UB2(0.0f)));
          b.embed(v, local_itv(LB2(0.0f), UB2(h)));
          const int ra = dfs(a, under);
          if(ra == 1 || ra == 3) { return ra; }
          const int rb = dfs(b, under);
          if(rb == 1 || rb == 3) { return rb; }
          return (ra == 2 || rb == 2) ? 2 : 0;
        };
        last_cls = 0;
        const int ans = dfs(start, false);
        if(ans == 1 && last_cls == 1) { box_verified_sat[bx] = 1; }
        if(ans == 0) { box_unsat[bx] = 1; }
        if(relu_verbose) { printf("  %s: box %d: %s (%ld nodes)\n", M.name, bx, ans == 0 ? "unsat" : ans == 1 ? "sat" : ans == 2 ? "unknown" : "node limit", count); }
        ++answers[ans];
        nodes += count;
        /** Soundness: a sampled solution of the sub-box contradicts `unsat`. */
        if(ans == 0) {
          std::vector<double> x(n0), val;
          std::mt19937 rng3(1000 + bx);  // not `rng2`, so that the sub-boxes do not depend on the answers
          for(int smp = 0; smp < samples; ++smp) {
            for(int k = 0; k < n0; ++k) { x[k] = (smp == 0) ? lo[k] : (smp == 1 ? hi[k] : lo[k] + (hi[k] - lo[k]) * U(rng3)); }
            if(classify(x, val) == 1) {
              if(relu_unsound < 5) { printf("  UNSOUND (relu split): box %d answered unsat, but has a solution\n", bx); }
              ++relu_unsound;
              break;
            }
          }
        }
      }
      printf("RESULT relu_split %s: boxes=%d sat=%ld unsat=%ld unknown=%ld node_limit=%ld nodes=%ld\n",
        M.name, relu_boxes, answers[1], answers[0], answers[2], answers[3], nodes);
    }
    for(int bx = 0; bx < relu_boxes; ++bx) {
      if(box_verified_sat[bx] && box_unsat[bx]) {
        if(relu_unsound < 5) { printf("  UNSOUND (relu split): box %d answered unsat by a mode, and has a solution found by another\n", bx); }
        ++relu_unsound;
      }
    }
    printf("RESULT relu_split: unsound=%d bad_points=%d\n", relu_unsound, relu_bad_points);
  }
  /** The deductions leave a directed rounding mode: the statistics below are printed to the nearest. */
  std::fesetround(FE_TONEAREST);
  printf("RESULT fp_passes=%ld fp_capped=%d\n", fp_passes, fp_capped);
  printf("RESULT boxes=%d empty=%d solutions_checked=%d unsound=%d unsound_bounds=%d\n",
    boxes, bot_plain, solutions, unsound, unsound_plain);
  printf("RESULT fdeduce_v2: stores_differing=%d fixpoint_passes_differing=%d products_by_a_constant=%.1f%% of the %ld MUL host time v1=%.3fs v2=%.3fs\n",
    v2_diff, v2_pass_diff, v2_mul ? 100.0 * v2_mul_const / v2_mul : 0.0, v2_mul, t_v1, t_v2);
  return unsound != 0 || unsound_plain != 0 || v2_diff != 0 || relu_unsound != 0 || relu_bad_points != 0;
}
