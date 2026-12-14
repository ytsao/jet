// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-forward_only` with `-arch fbarebones` (`include/fbarebones_forward.hpp`), with the real
// ONNX/vnnlib parsers of lala-parsing, the real preprocessing and the real bytecodes of PIR. No kernel is
// launched: the fixpoints run on the CPU, with the deductions of the kernel (`fdeduce_directed`: the
// bytecodes of the network with `fbarebones_forward::deduce_onto`, the others with `PIR::fdeduce`).
//
// It checks
//   1. the directions (`fbarebones_forward::analyze`): every output neuron `Y_*` is computed from the
//      inputs, every ReLU `r = max(p, 0)` is a bytecode of the network directed onto `r`, every comparison
//      `LEQ` is a bytecode of the property; and the directed bytecodes, evaluated as functions from the
//      inputs, give the values of the model (`classify`, as `fbarebones_host_test`);
//   2. on random sub-boxes of the input box, the forward fixpoint against the fixpoint of PIR:
//      * the projection onto `x` of `deduce_onto` is bitwise the one of `PIR::fdeduce`, on the states met;
//      * soundness: every sampled solution of the sub-box is in the forward store, and a sub-box proved
//        empty has none;
//      * the forward store contains the store of the fixpoint (when that one is not capped), and a sub-box
//        proved empty by the forward fixpoint is also proved empty by the fixpoint;
//      * the inputs are never changed (when no bytecode of the property reads an input);
//   3. a search that splits the widest input in two halves down to a fraction of the widest input of the
//      sub-box (then tries the middle), with the forward fixpoint and with the fixpoint: no `unsat` on a
//      sub-box with a sampled solution (a leaf is `sat` only if its point is a solution); it reports the answers and nodes.
//
// Usage: fbarebones_forward_test -arch fbarebones -disable_simplify -onnx_path net.onnx -vnnlib_path prop.vnnlib
// (`-disable_simplify` is set if it is missing, as the solver does with `-forward_only`.)
// Environment: TEST_BOXES (200), TEST_SAMPLES (400), TEST_SEED (1), TEST_FP_CAP (300 passes),
//   TEST_SEARCH_BOXES (10, 0 to skip 3.), TEST_SEARCH_NODES (3000), TEST_SEARCH_EPS (0.05), TEST_BITWISE
//   (300 bytecodes per state compared bitwise on a large model, all of them on a small one).
// Build: as `fbarebones_host_test.cu` (clang, `-frounding-math`, see there).

#include "fbarebones_dive_and_solve.hpp"
#include <cfenv>
#include <cstring>
#include <random>
#include <map>
#include <functional>

static bool host_rounding_ok() {
  volatile float va = 0.1f, vb = 3.0f;
  const float a = va, b = vb;
  return battery::mul_down<float>(a, b) < battery::mul_up<float>(a, b) && battery::add_down<float>(a, b) < battery::add_up<float>(a, b);
}

static int env_int(const char* name, int def) {
  const char* v = std::getenv(name);
  return v ? std::atoi(v) : def;
}

static double env_double(const char* name, double def) {
  const char* v = std::getenv(name);
  return v ? std::atof(v) : def;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if(!host_rounding_ok()) {
    printf("ERROR: the directed roundings of cuda-battery do not work on the CPU with this compiler (GCC bug 34678): build with clang.\n");
    return 2;
  }
  auto config = parse_args(argc, argv);
  CP<FItv> cp(config);
  cp.config.disable_simplify = true;
  cp.config.forward_only = true;
  cp.preprocess();
  if(cp.iprop->is_bot()) {
    printf("RESULT the preprocessing proved the model empty\n");
    return 0;
  }
  auto& store = *cp.store;
  auto& iprop = *cp.iprop;
  using Itv = typename std::remove_reference_t<decltype(iprop)>::Itv;
  const auto aty = store.aty();
  const int nv = store.vars();
  const int nb = iprop.num_deductions();
  if(cp.split->strategies_().size() == 0) {
    printf("RESULT no search strategy: nothing to test\n");
    return 0;
  }
  std::vector<int> input;
  const auto& strategy_vars = cp.split->strategies_()[0].vars;
  for(int k = 0; k < (int)strategy_vars.size(); ++k) { input.push_back(strategy_vars[k].vid()); }
  const int n0 = static_cast<int>(input.size());
  std::vector<char> is_input(nv, 0);
  for(int k = 0; k < n0; ++k) { is_input[input[k]] = 1; }
  auto name = [&](int v) { return std::string(cp.env.name_of(AVar(aty, v)).data()); };

  /** 1. The directions. */
  const fbarebones_forward::Analysis A = fbarebones_forward::analyze(cp);
  const auto& dir = A.direction;
  printf("RESULT model: inputs=%d vars=%d bytecodes=%d\n", n0, nv, nb);
  printf("RESULT directions: network=%d (onto x=%d y=%d z=%d, copies=%d) property=%d outputs=%d reached=%d\n",
    A.network, A.onto[1], A.onto[2], A.onto[3], A.copies, A.property, A.outputs, A.outputs_reached);
  {
    std::map<std::string, int> net_ops, prop_ops;
    for(int i = 0; i < nb; ++i) {
      const auto bc = iprop.load_deduce(i);
      (dir[i] == fbarebones_forward::BOTH ? prop_ops : net_ops)[std::string(string_of_sig(bc.op)) + (dir[i] == 2 ? "(y)" : dir[i] == 3 ? "(z)" : "")]++;
    }
    printf("  network:");
    for(auto& [k, v] : net_ops) { printf(" %s:%d", k.c_str(), v); }
    printf("\n  property:");
    for(auto& [k, v] : prop_ops) { printf(" %s:%d", k.c_str(), v); }
    printf("\n");
  }
  VStore<FItv, battery::standard_allocator> root(store);
  std::vector<char> is_constant(nv, 0);
  std::vector<double> value(nv, 0.0);
  for(int v = 0; v < nv; ++v) {
    const auto& d = root[v];
    if(!is_input[v] && !d.lb().is_top() && !d.ub().is_top() && d.lb().value() == d.ub().value()) {
      is_constant[v] = 1; value[v] = d.lb().value();
    }
  }
  int direction_errors = 0;
  auto direction_error = [&](const char* what, int i) {
    if(direction_errors < 10) {
      const auto bc = iprop.load_deduce(i);
      printf("  DIRECTION: %s: bytecode %d, %s = %s %s %s (direction %d)\n", what, i, name(bc.x.vid()).c_str(),
        name(bc.y.vid()).c_str(), string_of_sig(bc.op), name(bc.z.vid()).c_str(), dir[i]);
    }
    ++direction_errors;
  };
  if(A.outputs == 0 || A.outputs_reached != A.outputs) {
    printf("  DIRECTION: %d of the %d outputs are computed from the inputs\n", A.outputs_reached, A.outputs);
    ++direction_errors;
  }
  bool property_reads_inputs = false;
  for(int i = 0; i < nb; ++i) {
    const auto bc = iprop.load_deduce(i);
    const int x = bc.x.vid(), y = bc.y.vid(), z = bc.z.vid();
    if(bc.op == MAX && ((is_constant[z] && value[z] == 0 && !is_constant[y]) || (is_constant[y] && value[y] == 0 && !is_constant[z]))) {
      if(dir[i] != fbarebones_forward::ONTO_X) { direction_error("a ReLU not directed onto its output", i); }
    }
    if(bc.op == LEQ && dir[i] != fbarebones_forward::BOTH) { direction_error("a comparison in the network", i); }
    if(dir[i] == fbarebones_forward::BOTH && (is_input[x] || is_input[y] || is_input[z])) { property_reads_inputs = true; }
  }

  /** The values of the model at the input `x` (as `fbarebones_host_test`): 1 if it is a solution, 0 if
   * not, -1 if too close to tell. */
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
      for(int i = 0; i < nb; ++i) {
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
    for(int i = 0; i < nb; ++i) {
      const auto bc = iprop.load_deduce(i);
      const int a = bc.x.vid(), b = bc.y.vid(), c = bc.z.vid();
      if(!known[a] || !known[b] || !known[c]) { return -1; }
      const double Av = val[a], Bv = val[b], C = val[c];
      auto near = [&](double p, double q) { return std::fabs(p - q) <= 1e-9 * (1.0 + std::fabs(p) + std::fabs(q)); };
      switch(bc.op) {
        case ADD: if(!near(Av, Bv + C)) return 0; break;
        case MUL: if(!near(Av, Bv * C)) return 0; break;
        case MIN: if(!near(Av, std::min(Bv, C))) return 0; break;
        case MAX: if(!near(Av, std::max(Bv, C))) return 0; break;
        case LEQ:
          if(std::fabs(Bv - C) < tol) { uncertain = true; break; }
          if(Av != (Bv <= C ? 1.0 : 0.0)) return 0;
          break;
        case EQ:
          if(Av == 1.0) { if(!near(Bv, C)) return 0; }
          else if(Av == 0.0) { if(near(Bv, C)) uncertain = true; }
          break;
        default: return -1;
      }
    }
    for(int v = 0; v < nv; ++v) {
      const double lb = root[v].lb().value(), ub = root[v].ub().value();
      if(val[v] < lb - tol || val[v] > ub + tol) { return 0; }
      if(!is_input[v] && lb != ub && ((val[v] != lb && std::fabs(val[v] - lb) < tol) || (val[v] != ub && std::fabs(val[v] - ub) < tol))) {
        uncertain = true;
      }
    }
    return uncertain ? -1 : 1;
  };

  /** The directed bytecodes, evaluated as functions from the inputs, in the order of the directions:
   * they must compute every variable of the network, with the values of `classify`. */
  std::mt19937 rng(env_int("TEST_SEED", 1));
  std::uniform_real_distribution<double> U(0.0, 1.0);
  int evaluation_errors = 0;
  for(int s = 0; s < 20; ++s) {
    std::vector<double> x(n0), val;
    for(int k = 0; k < n0; ++k) {
      const double L = root[input[k]].lb().value(), H = root[input[k]].ub().value();
      x[k] = L + (H - L) * U(rng);
    }
    classify(x, val);
    std::vector<char> known(nv, 0);
    std::vector<double> fv(nv, 0.0);
    for(int v = 0; v < nv; ++v) { if(is_constant[v]) { fv[v] = value[v]; known[v] = 1; } }
    for(int k = 0; k < n0; ++k) { fv[input[k]] = x[k]; known[input[k]] = 1; }
    for(bool changed = true; changed; ) {
      changed = false;
      for(int i = 0; i < nb; ++i) {
        if(dir[i] == fbarebones_forward::BOTH) { continue; }
        const auto bc = iprop.load_deduce(i);
        const int a = bc.x.vid(), b = bc.y.vid(), c = bc.z.vid();
        const int t = dir[i] == 1 ? a : dir[i] == 2 ? b : c;
        if(known[t]) { continue; }
        const int o1 = dir[i] == 1 ? b : a, o2 = dir[i] == 3 ? b : c;
        if(bc.op == EQ) { if(known[dir[i] == 2 ? c : b]) { fv[t] = fv[dir[i] == 2 ? c : b]; known[t] = 1; changed = true; } continue; }
        if(!known[o1] || !known[o2]) { continue; }
        double r = 0;
        switch(bc.op) {
          case ADD: r = dir[i] == 1 ? fv[b] + fv[c] : (dir[i] == 2 ? fv[a] - fv[c] : fv[a] - fv[b]); break;
          case MUL: r = fv[b] * fv[c]; break;
          case MIN: r = std::min(fv[b], fv[c]); break;
          case MAX: r = std::max(fv[b], fv[c]); break;
          default: break;
        }
        fv[t] = r; known[t] = 1; changed = true;
      }
    }
    for(int i = 0; i < nb; ++i) {
      if(dir[i] == fbarebones_forward::BOTH) { continue; }
      const auto bc = iprop.load_deduce(i);
      const int t = dir[i] == 1 ? bc.x.vid() : dir[i] == 2 ? bc.y.vid() : bc.z.vid();
      if(!known[t] || std::fabs(fv[t] - val[t]) > 1e-9 * (1.0 + std::fabs(val[t]))) {
        if(evaluation_errors < 5) { printf("  EVALUATION: %s = %.12g by the directions, %.12g by the model\n", name(t).c_str(), fv[t], val[t]); }
        ++evaluation_errors;
      }
    }
  }
  printf("RESULT directions: errors=%d evaluation_errors=%d property_reads_inputs=%s\n", direction_errors, evaluation_errors, property_reads_inputs ? "yes" : "no");

  /** 2. The fixpoints. */
  using HostStore = VStore<FItv, battery::standard_allocator>;
  const int fp_cap = env_int("TEST_FP_CAP", 300);
  const float eps = cp.config.epsilon;
  long bitwise_checked = 0, bitwise_diff = 0;
  /** The bytecodes compared by `check_bitwise`: all those directed onto `x`, or `TEST_BITWISE` (300) of
   * them drawn at random on a large model (each comparison copies the store twice). */
  std::vector<int> onto_x;
  for(int i = 0; i < nb; ++i) { if(dir[i] == fbarebones_forward::ONTO_X) { onto_x.push_back(i); } }
  const size_t bitwise_max = static_cast<size_t>(nv) * onto_x.size() > 20000000 ? env_int("TEST_BITWISE", 300) : onto_x.size();
  /** Compares the projection onto `x` of `deduce_onto` with `PIR::fdeduce`, from the state of `store`. */
  auto check_bitwise = [&]() {
    if(store.is_bot()) { return; }
    HostStore state(store);
    for(size_t j = 0; j < bitwise_max; ++j) {
      const int i = bitwise_max == onto_x.size() ? onto_x[j] : onto_x[rng() % onto_x.size()];
      const auto bc = iprop.load_deduce(i);
      state.copy_to(store);
      iprop.fdeduce(i, eps);
      const bool bot_a = store.is_bot();
      const float al = store[bc.x].lb().value(), au = store[bc.x].ub().value();
      state.copy_to(store);
      fbarebones_forward::deduce_onto<Itv>(store, bc, fbarebones_forward::ONTO_X);
      const bool bot_b = store.is_bot();
      const float bl = store[bc.x].lb().value(), bu = store[bc.x].ub().value();
      ++bitwise_checked;
      if(bot_a != bot_b || (!bot_a && (std::memcmp(&al, &bl, sizeof(float)) != 0 || std::memcmp(&au, &bu, sizeof(float)) != 0))) {
        if(bitwise_diff < 5) { printf("  BITWISE: bytecode %d (%s): fdeduce [%.9g, %.9g], deduce_onto [%.9g, %.9g]\n", i, string_of_sig(bc.op), al, au, bl, bu); }
        ++bitwise_diff;
      }
    }
    state.copy_to(store);
  };
  /** The fixpoint, forward (`-forward_only`) or of PIR. \return whether it was capped. */
  auto fixpoint = [&](bool forward) {
    bool changed = true;
    int it = 0;
    for(; changed && !store.is_bot() && it < fp_cap; ++it) {
      changed = false;
      for(int i = 0; i < nb; ++i) {
        const bool c = (forward && dir[i] != fbarebones_forward::BOTH)
          ? fbarebones_forward::deduce_onto<Itv>(store, iprop.load_deduce(i), dir[i])
          : static_cast<bool>(iprop.fdeduce(i, eps));
        changed = changed || c;
      }
    }
    return changed && !store.is_bot();
  };
  const int boxes = env_int("TEST_BOXES", 200);
  const int samples = env_int("TEST_SAMPLES", 400);
  using local_itv = typename FItv::local_type;
  using LB2 = typename local_itv::LB;
  using UB2 = typename local_itv::UB;
  int unsound = 0, solutions = 0, empty_fwd = 0, empty_full = 0, capped_full = 0, capped_fwd = 0;
  int not_contained = 0, empty_only_fwd = 0, inputs_changed = 0;
  double width_ratio = 0;
  int width_count = 0;
  /** The output neurons, for the widths. */
  std::vector<int> outputs;
  for(int v = 0; v < nv; ++v) { if(name(v).rfind("Y_", 0) == 0) { outputs.push_back(v); } }
  auto random_box = [&](std::mt19937& g, int bx, double wmin, double wmax, std::vector<double>& lo, std::vector<double>& hi) {
    std::fesetround(FE_TONEAREST);
    lo.assign(n0, 0); hi.assign(n0, 0);
    for(int k = 0; k < n0; ++k) {
      const double L = root[input[k]].lb().value(), H = root[input[k]].ub().value();
      if(bx == 0) { lo[k] = L; hi[k] = H; continue; }
      const double w = (H - L) * (wmin + (wmax - wmin) * U(g));
      const double a = L + (H - L - w) * U(g);
      lo[k] = static_cast<float>(a);
      hi[k] = std::min(H, static_cast<double>(static_cast<float>(a + w)));
      if(hi[k] < lo[k]) { hi[k] = lo[k]; }
    }
  };
  auto load_box = [&](const std::vector<double>& lo, const std::vector<double>& hi) {
    root.copy_to(store);
    for(int k = 0; k < n0; ++k) {
      store.embed(input[k], local_itv(LB2(static_cast<float>(lo[k])), UB2(static_cast<float>(hi[k]))));
    }
  };
  for(int bx = 0; bx < boxes; ++bx) {
    std::vector<double> lo, hi;
    random_box(rng, bx, 0.05, 1.0, lo, hi);
    load_box(lo, hi);
    HostStore box(store);
    check_bitwise();
    capped_fwd += fixpoint(true);
    check_bitwise();
    HostStore fwd(store);
    load_box(lo, hi);
    const bool cap = fixpoint(false);
    capped_full += cap;
    check_bitwise();
    HostStore full(store);
    std::fesetround(FE_TONEAREST);
    empty_fwd += fwd.is_bot();
    empty_full += full.is_bot();
    if(fwd.is_bot() && !full.is_bot() && !cap) { ++empty_only_fwd; }
    if(!fwd.is_bot() && !property_reads_inputs) {
      for(int k = 0; k < n0; ++k) {
        if(fwd[input[k]].lb().value() != box[input[k]].lb().value() || fwd[input[k]].ub().value() != box[input[k]].ub().value()) { ++inputs_changed; break; }
      }
    }
    if(!fwd.is_bot() && !full.is_bot() && !cap) {
      for(int v = 0; v < nv; ++v) {
        if(fwd[v].lb().value() > full[v].lb().value() || fwd[v].ub().value() < full[v].ub().value()) {
          if(not_contained < 5) { printf("  CONTAINMENT: box %d, %s forward [%.9g, %.9g] fixpoint [%.9g, %.9g]\n", bx, name(v).c_str(),
            fwd[v].lb().value(), fwd[v].ub().value(), full[v].lb().value(), full[v].ub().value()); }
          ++not_contained;
          break;
        }
      }
      double wf = 0, wp = 0;
      for(int v : outputs) {
        wf += (double)fwd[v].ub().value() - fwd[v].lb().value();
        wp += (double)full[v].ub().value() - full[v].lb().value();
      }
      if(wp > 1e-12 && std::isfinite(wf) && std::isfinite(wp)) { width_ratio += wf / wp; ++width_count; }
    }
    std::vector<double> x(n0), val;
    for(int s = 0; s < samples; ++s) {
      for(int k = 0; k < n0; ++k) { x[k] = (s == 0) ? lo[k] : (s == 1 ? hi[k] : lo[k] + (hi[k] - lo[k]) * U(rng)); }
      if(classify(x, val) != 1) { continue; }
      ++solutions;
      if(fwd.is_bot()) {
        if(unsound < 10) { printf("  UNSOUND: box %d proved empty by the forward fixpoint, but has a solution\n", bx); }
        ++unsound;
        break;
      }
      for(int v = 0; v < nv; ++v) {
        const double tol = 1e-9 * (1.0 + std::fabs(val[v]));
        if(val[v] < fwd[v].lb().value() - tol || val[v] > fwd[v].ub().value() + tol) {
          if(unsound < 10) { printf("  UNSOUND: box %d, %s = %.12g outside [%.12g, %.12g]\n", bx, name(v).c_str(), val[v], fwd[v].lb().value(), fwd[v].ub().value()); }
          ++unsound;
          break;
        }
      }
    }
  }
  std::fesetround(FE_TONEAREST);
  printf("RESULT boxes=%d empty_forward=%d empty_fixpoint=%d capped_forward=%d capped_fixpoint=%d solutions_checked=%d unsound=%d\n",
    boxes, empty_fwd, empty_full, capped_fwd, capped_full, solutions, unsound);
  printf("RESULT forward: bitwise_onto_x=%ld/%ld differing, not_contained=%d empty_only_forward=%d inputs_changed=%d output_width_ratio=%.3f\n",
    bitwise_diff, bitwise_checked, not_contained, empty_only_fwd, inputs_changed, width_count ? width_ratio / width_count : 0.0);

  /** 3. The search: split the widest input in two halves down to `TEST_SEARCH_EPS` times the widest
   * input of the sub-box, then the middle of the box. */
  const int search_boxes = env_int("TEST_SEARCH_BOXES", 10);
  const long node_limit = env_int("TEST_SEARCH_NODES", 3000);
  const double eps_frac = env_double("TEST_SEARCH_EPS", 0.05);
  int search_unsound = 0;
  for(int forward = 1; forward >= 0 && search_boxes > 0; --forward) {
    std::mt19937 rng2(7);
    long answers[4] = {0, 0, 0, 0}, nodes = 0;
    for(int bx = 0; bx < search_boxes; ++bx) {
      std::vector<double> lo, hi;
      random_box(rng2, bx, 0.02, 0.3, lo, hi);
      load_box(lo, hi);
      HostStore start(store);
      double max_width = 0;
      for(int k = 0; k < n0; ++k) { max_width = std::max(max_width, hi[k] - lo[k]); }
      const float split_eps = static_cast<float>(eps_frac * max_width);
      long count = 0;
      bool unknown_leaf = false;
      /** 0: unsat, 1: sat, 2: unknown, 3: node limit. */
      std::function<int(const HostStore&, bool)> dfs = [&](const HostStore& node, bool point) -> int {
        if(++count > node_limit) { return 3; }
        node.copy_to(store);
        fixpoint(forward == 1);
        if(store.is_bot()) { if(point) { unknown_leaf = true; return 2; } return 0; }
        if(point) {
          std::vector<double> x(n0), val;
          for(int k = 0; k < n0; ++k) { x[k] = store[input[k]].lb().value(); }
          const int cls = classify(x, val);
          if(cls == 1) { return 1; }
          unknown_leaf = true;
          return 2;
        }
        HostStore here(store);
        int widest = -1;
        float w_best = 0;
        for(int k = 0; k < n0; ++k) {
          const float w = here[input[k]].ub().value() - here[input[k]].lb().value();
          if(w > split_eps && w > w_best) { widest = k; w_best = w; }
        }
        if(widest == -1) {
          HostStore leaf(here);
          for(int k = 0; k < n0; ++k) {
            const float mid = battery::midpoint(here[input[k]].lb().value(), here[input[k]].ub().value());
            leaf.embed(input[k], local_itv(LB2(mid), UB2(mid)));
          }
          return dfs(leaf, true);
        }
        const float l = here[input[widest]].lb().value(), h = here[input[widest]].ub().value(), mid = battery::midpoint(l, h);
        HostStore a(here), b(here);
        a.embed(input[widest], local_itv(LB2(l), UB2(mid)));
        b.embed(input[widest], local_itv(LB2(mid), UB2(h)));
        const int ra = dfs(a, false);
        if(ra == 1 || ra == 3) { return ra; }
        const int rb = dfs(b, false);
        if(rb == 1 || rb == 3) { return rb; }
        return (ra == 2 || rb == 2) ? 2 : 0;
      };
      int ans = dfs(start, false);
      if(ans == 0 && unknown_leaf) { ans = 2; }
      std::fesetround(FE_TONEAREST);
      ++answers[ans];
      nodes += count;
      if(ans == 0) {
        std::vector<double> x(n0), val;
        std::mt19937 rng3(1000 + bx);
        for(int s = 0; s < samples; ++s) {
          for(int k = 0; k < n0; ++k) { x[k] = (s == 0) ? lo[k] : (s == 1 ? hi[k] : lo[k] + (hi[k] - lo[k]) * U(rng3)); }
          if(classify(x, val) == 1) {
            if(search_unsound < 5) { printf("  UNSOUND (search, %s): box %d answered unsat, but has a solution\n", forward ? "forward" : "fixpoint", bx); }
            ++search_unsound;
            break;
          }
        }
      }
    }
    printf("RESULT search %s: boxes=%d unsat=%ld sat=%ld unknown=%ld node_limit=%ld nodes=%ld\n", forward ? "forward " : "fixpoint",
      search_boxes, answers[0], answers[1], answers[2], answers[3], nodes);
  }
  printf("RESULT search: unsound=%d\n", search_unsound);
  const bool fail = direction_errors != 0 || evaluation_errors != 0 || unsound != 0 || bitwise_diff != 0 || not_contained != 0
    || empty_only_fwd != 0 || inputs_changed != 0 || search_unsound != 0;
  printf("RESULT %s\n", fail ? "FAIL" : "OK");
  return fail ? 1 : 0;
}
