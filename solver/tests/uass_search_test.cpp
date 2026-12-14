// Copyright 2026 Yi-Nung Tsao
//
// Host test of the underapproximation of the input split of `-arch jet` and `-arch fbarebones`
// (`include/uass.hpp`, `BlockData::split`, `lattice_smallest_split`, `input_order_split` and
// `push_decision`), with the real lala types and the propagation of JET (`search_replay_common.hpp`).
//
// The search of the GPU runs in a block, so this test replays it on one thread:
//   * `split`: the lines of `BlockData::split`, `lattice_smallest_split` (every variable order),
//     `input_order_split` and `push_decision` (every value order with an underapproximation, and
//     `split`), with `uass::mark` and `uass::push_point_decision` (the functions of the kernel);
//   * the loop of `gpu_fbarebones_solve`: the dive to `2^sub` subproblems, the skipped subtrees, the
//     test of a split that pushes nothing (`decisions[depth_before_branch]`), the backtracking with
//     the ropes, the restore of the store and of the strategy, `uass::backtrack` and `uass::reset`.
// It is compared with a depth-first search written from the definition of the search: split the
// variable chosen by the variable order while one is wider than `epsilon`; then, on the epsilon-box,
// `split` fixes all the variables at their middle at once, and the other value orders one variable at
// a time; a failure is a proof unless a decision of the path fixes a variable to a point, and then it
// is an unknown (the stores of its nodes are those of the kernel, see `InputSearch`). On random networks, input boxes, properties and epsilons, it checks that
//   1. no `unsat` is answered for a box where a sampled point satisfies the property (soundness);
//   2. every `sat` point satisfies the property when the network is evaluated in `double`;
//   3. the loop of the kernel gives the same answer as the depth-first search, for several numbers of
//      subproblems, and stops (the node limit is not reached);
//   4. in that loop, `uass::is_uass` holds at a node exactly when a decision of its path (or of the
//      dive) underapproximates;
//   5. the two examples where `split` answered a wrong `unsat` and split forever before the fix are
//      answered `unknown` in a few nodes (`sat` with `mid_lb_split`, whose lower bounds are
//      solutions), and a box whose first variable is narrower than `epsilon` from the start (so that
//      it is before `next_unassigned_var`) is answered `sat`;
//   6. an input wider than epsilon whose bounds are adjacent floats is not split (its middle is one of
//      its bounds) but fixed as a domain of the epsilon-box: answered in a few nodes.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/uass_search_test.cpp -o uass_search_test
//   ./uass_search_test [instances=150] [seed=1]

#include "input_split_replay.hpp"

// --------------------------------------------------------------- the loop of the kernel ----

struct ReplayResult {
  Answer answer;
  long nodes = 0;
  long uass_mismatches = 0;
  std::vector<double> point;
};

/** `gpu_fbarebones_solve` for one block and `2^power` subproblems, on one thread, and the answer of
 * the host (`jet_dive_and_solve`, `fbarebones_dive_and_solve`): sat, unknown if a node is unknown or
 * the search is not exhaustive, unsat; `CUTOFF` when the node limit is reached. */
static ReplayResult kernel_replay(const Net& net, Propagator& propagate, const NStore& root, const Strategy& S, int power, long node_limit) {
  ReplayResult r;
  const int n0 = net.num_inputs();
  ReplayBlock b;
  NStore store(root), root_store(root);
  long solutions = 0, unknowns = 0;
  bool stop = false, exhaustive = true;
  std::vector<char> under(1 << 16, 0);
  bool dive_under = false;
  bool diving = false;
  auto expected_under = [&]() {
    bool e = dive_under;
    for(int d = 0; !diving && d < b.depth; ++d) { e = e || under[d]; }
    return e;
  };
  auto propagate_node = [&]() {
    r.uass_mismatches += uass::is_uass(b) != expected_under();
    propagate(store);
    if(++r.nodes >= node_limit) { stop = true; exhaustive = false; }
    if(!store.is_bot()) {
      bool all_fixed = true;
      for(int k = 0; k < n0; ++k) { all_fixed = all_fixed && store[k].lb().value() == store[k].ub().value(); }
      if(all_fixed) {
        ++solutions; stop = true;
        r.point.resize(n0);
        for(int k = 0; k < n0; ++k) { r.point[k] = store[k].lb().value(); }
        return true;
      }
      return false;
    }
    if(uass::is_uass(b)) { ++unknowns; }
    return true;
  };
  const size_t num_subproblems = size_t{1} << power;
  size_t next_subproblem = 1;
  size_t subproblem_idx = 0;
  while(subproblem_idx < num_subproblems && !stop) {
    /** C. */
    b.current_strategy = 0;
    b.next_unassigned_var = 0;
    b.depth = 0;
    uass::reset(b);
    dive_under = false;
    root.copy_to(store);
    /** D. The dive. */
    diving = true;
    int remaining_depth = power;
    bool is_leaf_node = false;
    while(remaining_depth > 0 && !is_leaf_node && !stop) {
      is_leaf_node = propagate_node();
      if(!is_leaf_node) {
        const bool u = split(b, store, S, n0);
        if(b.decisions[0].var.is_untyped()) {
          is_leaf_node = true;
          exhaustive = false;
        }
        else {
          dive_under = dive_under || u;
          --remaining_depth;
          --b.depth;
          const size_t branch_idx = (subproblem_idx & (size_t{1} << remaining_depth)) >> remaining_depth;
          if(branch_idx == 1 && b.decisions[0].ropes[0] == b.decisions[0].ropes[1]) { is_leaf_node = true; }
          else { store.embed(b.decisions[0].var, b.decisions[0].children[branch_idx]); }
        }
      }
    }
    diving = false;
    if(is_leaf_node && !stop) {
      /** E. Skip the subtree. */
      const size_t next_idx = ((subproblem_idx >> remaining_depth) + size_t{1}) << remaining_depth;
      next_subproblem = std::max(next_subproblem, next_idx);
    }
    else if(!stop) {
      /** F. Solve the subproblem. */
      while(!stop) {
        is_leaf_node = propagate_node();
        if(!is_leaf_node) {
          if(b.depth == 0) {
            store.copy_to(root_store);
            b.snapshot_root_strategy = b.current_strategy;
            b.snapshot_next_unassigned_var = b.next_unassigned_var;
          }
          const int depth_before_branch = b.depth;
          const bool u = split(b, store, S, n0);
          if(b.decisions[depth_before_branch].var.is_untyped()) {
            is_leaf_node = true;
            exhaustive = false;
          }
          else {
            under[depth_before_branch] = u;
            store.embed(b.decisions[b.depth-1].var, b.decisions[b.depth-1].next());
          }
        }
        if(is_leaf_node) {
          if(b.depth == 0) { break; }
          b.depth = b.decisions[b.depth-1].ropes[b.decisions[b.depth-1].current_idx];
          if(b.depth == -1) { break; }
          root_store.copy_to(store);
          for(int i = 0; i < b.depth - 1; ++i) { store.embed(b.decisions[i].var, b.decisions[i].current()); }
          store.embed(b.decisions[b.depth-1].var, b.decisions[b.depth-1].next());
          uass::backtrack(b);
          b.current_strategy = b.snapshot_root_strategy;
          b.next_unassigned_var = b.snapshot_next_unassigned_var;
        }
      }
    }
    /** G. */
    subproblem_idx = next_subproblem++;
  }
  if(solutions > 0) { r.answer = SAT; }
  else if(r.nodes >= node_limit) { r.answer = CUTOFF; }
  else if(unknowns > 0 || !exhaustive) { r.answer = UNKNOWN; }
  else { r.answer = UNSAT; }
  return r;
}

// --------------------------------------------------------------- the definition -----------
/** The search, from its definition (see the top of the file), as a recursion.
 * The propagation of JET with the symbolic rounds does not always reach the same fixpoint from two
 * stores of the same box, so the stores of the nodes are those of the kernel: a left child is its
 * parent after propagation with the decision, the right child of a decision of the dive also, and the
 * right child of a decision below the dive (`power` decisions) is restored from the root of the
 * subproblem (the store at depth `power`, after propagation) with the decisions of its path. */
struct InputSearch {
  Propagator& propagate;
  Strategy S;
  int n0;
  int power = 0;
  long nodes = 0, node_limit = 200000;
  std::vector<double> point;
  NStore sub_root;
  std::vector<std::pair<int, local_itv>> path;  // the decisions of the current path below the dive

  InputSearch(Propagator& propagate, Strategy S, int n0, int power, const NStore& root)
   : propagate(propagate), S(S), n0(n0), power(power), sub_root(root) {}

  static Answer combine(Answer a, Answer b) {
    if(a == SAT || b == SAT) { return SAT; }
    if(a == CUTOFF || b == CUTOFF) { return CUTOFF; }
    return (a == UNKNOWN || b == UNKNOWN) ? UNKNOWN : UNSAT;
  }

  /** The children `c[0..num)` of the variable `v` of the node `st` (after propagation) at `depth`. */
  Answer children(const NStore& st, int depth, int v, const local_itv* c, int num, bool under) {
    Answer r = UNSAT;
    for(int i = 0; i < num; ++i) {
      NStore child(st);
      if(i > 0 && depth >= power) {
        sub_root.copy_to(child);
        for(const auto& [var, itv] : path) { child.embed(var, itv); }
      }
      child.embed(v, c[i]);
      if(depth >= power) { path.push_back({v, c[i]}); }
      r = combine(r, solve(std::move(child), under, depth + 1));
      if(depth >= power) { path.pop_back(); }
      if(r == SAT || r == CUTOFF) { return r; }
    }
    return r;
  }

  Answer solve(NStore st, bool under = false, int depth = 0) {
    if(++nodes >= node_limit) { return CUTOFF; }
    propagate(st);
    if(st.is_bot()) { return under ? UNKNOWN : UNSAT; }
    bool all_points = true;
    for(int k = 0; k < n0; ++k) { all_points = all_points && st[k].lb().value() == st[k].ub().value(); }
    if(all_points) {
      point.resize(n0);
      for(int k = 0; k < n0; ++k) { point[k] = st[k].lb().value(); }
      return SAT;
    }
    if(depth == power) { st.copy_to(sub_root); }
    const InputChoice ch = choose_input_children(st, S, n0);
    if(ch.num == 0) { return UNKNOWN; }  // nothing to branch on: the search is not exhaustive
    return children(st, depth, ch.var, ch.c, ch.num, under || ch.under);
  }
};

// --------------------------------------------------------------- the examples --------------
/** `o = |x_k - c|` through two ReLUs (`relu(x_k - c) + relu(c - x_k)`), with two inputs. */
static Net abs_net(int k, float c) {
  Net net;
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_INPUT, 0, 2, -1, -1, 0, 0, 0});
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_AFFINE, 2, 2, 0, -1, 0, 0, 1});
  // weights: c * size + j (input c, neuron j)
  net.weights = {0.0f, 0.0f, 0.0f, 0.0f};
  net.weights[k * 2 + 0] = 1.0f;
  net.weights[k * 2 + 1] = -1.0f;
  net.biases = {-c, c};
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_AFFINE, 4, 1, 1, -1, 4, 2, 0});
  net.weights.push_back(1.0f); net.weights.push_back(1.0f); net.biases.push_back(0.0f);
  net.num_neurons = 5;
  net.output_layer = 2;
  return net;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const int instances = argc > 1 ? std::atoi(argv[1]) : 150;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  int failures = 0;
  const char* names[] = {"unsat", "sat", "unknown", "node limit"};

  /** 5. The examples. */
  {
    /** `expected`: with `split` and `mid_split` (the middle only), `expected_mid_lb`: with `mid_lb_split`
     * (the middle, then the lower bound, of each variable). */
    struct Example { const char* name; int k; float c; float x0[2]; float x1[2]; float o_min; Answer expected; Answer expected_mid_lb; };
    const Example examples[] = {
      /** No solution at the middle 0.5 of x1, solutions in [0.49, 0.495] u [0.505, 0.51]: `split` split
       * forever before the fix. */
      {"|x1 - 0.5| >= 0.005, x0 in [0, 0.01], x1 in [0.49, 0.51]", 1, 0.5f, {0.0f, 0.01f}, {0.49f, 0.51f}, 0.005f, UNKNOWN, SAT},
      /** x0 is the variable of the decision of `split`: `x0 = 0.005` is refuted, the box was proved empty
       * (wrong `unsat`, the solutions are x0 in [0, 0.003] u [0.007, 0.01]). */
      {"|x0 - 0.005| >= 0.002, x0 in [0, 0.01], x1 in [0.49, 0.51]", 0, 0.005f, {0.0f, 0.01f}, {0.49f, 0.51f}, 0.002f, UNKNOWN, SAT},
      /** x0 is narrower than epsilon from the start, x1 is split: `next_unassigned_var` passes x0, which
       * must still be fixed (every point is a solution). */
      {"|x1 - 0.5| >= 0, x0 in [0, 0.01], x1 in [0, 1]", 1, 0.5f, {0.0f, 0.01f}, {0.0f, 1.0f}, 0.0f, SAT, SAT},
    };
    for(const Example& E : examples) {
      Net net = abs_net(E.k, E.c);
      Prop prop;
      NStore root(AType{0}, net.num_neurons);
      root.embed(0, local_itv(LB2(E.x0[0]), UB2(E.x0[1])));
      root.embed(1, local_itv(LB2(E.x1[0]), UB2(E.x1[1])));
      root.embed(4, local_itv(LB2(E.o_min), UB2::top()));
      Propagator propagate(net, prop, false, false);
      for(LO lo : {LO::SPLIT, LO::MID_SPLIT, LO::MID_LB_SPLIT}) {
        for(int power : {0, 2}) {
          const Strategy S{VO::ANTI_FIRST_FAIL, lo, 0.05f};
          const ReplayResult r = kernel_replay(net, propagate, root, S, power, 20000);
          std::fesetround(FE_TONEAREST);
          const Answer expected = lo == LO::MID_LB_SPLIT ? E.expected_mid_lb : E.expected;
          const bool ok = r.answer == expected && r.uass_mismatches == 0 && r.nodes < 1000;
          printf("example %s, %s, -sub %d: %s in %ld nodes%s\n", E.name, string_of_value_order(lo), power,
            names[r.answer], r.nodes, ok ? "" : "  <-- FAILED");
          failures += !ok;
        }
      }
    }
  }

  /** 6. An input wider than epsilon whose bounds are adjacent floats (x1 in [16, 16+]: their spacing,
   * 1.9e-6, exceeds epsilon = 1e-6): its middle rounds to 16, so a decision on it has its parent as a
   * child, and the input split split it forever before `uass::splittable`. It is now fixed as a domain of
   * the epsilon-box, at its middle: 16 (refuted, o = 0 < (16+ - 16) / 2: unknown) or 16+ (a solution:
   * sat), depending on the rounding of the middle (upward on the host during the propagation, to nearest
   * on the GPU). Either answer in a few nodes; before the fix, the node limit. */
  {
    Net net = abs_net(1, 16.0f);
    Prop prop;
    NStore root(AType{0}, net.num_neurons);
    const float up = std::nextafter(16.0f, 100.0f);
    root.embed(0, local_itv(LB2(0.0f), UB2(0.0f)));
    root.embed(1, local_itv(LB2(16.0f), UB2(up)));
    root.embed(4, local_itv(LB2((up - 16.0f) / 2), UB2::top()));
    Propagator propagate(net, prop, false, false);
    for(VO vo : {VO::ANTI_FIRST_FAIL, VO::INPUT_ORDER}) {
      for(LO lo : {LO::SPLIT, LO::MID_SPLIT, LO::MID_LB_SPLIT}) {
        for(int power : {0, 2}) {
          const Strategy S{vo, lo, 1e-6f};
          const ReplayResult r = kernel_replay(net, propagate, root, S, power, 20000);
          std::fesetround(FE_TONEAREST);
          const bool sat_ok = r.answer == SAT && r.point.size() == 2 && r.point[1] == static_cast<double>(up);
          const bool ok = (r.answer == UNKNOWN || sat_ok) && r.uass_mismatches == 0 && r.nodes < 100;
          printf("example x1 in [16, 16+], epsilon 1e-6 (adjacent floats), %s, %s, -sub %d: %s in %ld nodes%s\n",
            vo == VO::INPUT_ORDER ? "input_order" : "anti_first_fail", string_of_value_order(lo), power,
            names[r.answer], r.nodes, ok ? "" : "  <-- FAILED");
          failures += !ok;
        }
      }
    }
  }

  /** 1-4. Random networks. */
  struct Config { const char* name; bool sym; Strategy S; };
  const Config configs[] = {
    {"intervals, anti_first_fail split", false, {VO::ANTI_FIRST_FAIL, LO::SPLIT, 0}},
    {"intervals, anti_first_fail mid_split", false, {VO::ANTI_FIRST_FAIL, LO::MID_SPLIT, 0}},
    {"intervals, first_fail lb_split", false, {VO::FIRST_FAIL, LO::LB_SPLIT, 0}},
    {"intervals, largest ub_split", false, {VO::LARGEST, LO::UB_SPLIT, 0}},
    {"intervals, anti_first_fail mid_lb_split", false, {VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0}},
    {"intervals, smallest mid_ub_split", false, {VO::SMALLEST, LO::MID_UB_SPLIT, 0}},
    {"intervals, input_order split (no underapproximation)", false, {VO::INPUT_ORDER, LO::SPLIT, 0}},
    {"intervals + symbolic, anti_first_fail split", true, {VO::ANTI_FIRST_FAIL, LO::SPLIT, 0}},
    {"intervals + symbolic, anti_first_fail mid_lb_split", true, {VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0}},
  };
  const unsigned instance_seed = rng();
  for(const Config& C : configs) {
    std::mt19937 gen(instance_seed);
    long answers[4] = {0, 0, 0, 0}, nodes = 0, unsound = 0, bad_points = 0, with_solution = 0;
    long replays = 0, replay_diff = 0, uass_mismatches = 0, cutoffs = 0;
    for(int t = 0; t < instances; ++t) {
      std::fesetround(FE_TONEAREST);
      const int n0 = 1 + (int)(gen() % 3);
      Net net = make_net(gen, n0, 2 + (int)(gen() % 4), 1 + (int)(gen() % 2), false, 2);
      std::uniform_real_distribution<double> uc(-1, 1), uw(0.05, 0.4), u01(0, 1);
      std::vector<double> lo(n0), hi(n0);
      NStore root(AType{0}, net.num_neurons);
      double max_width = 0;
      for(int i = 0; i < n0; ++i) {
        const double c = uc(gen), w = uw(gen) * (gen() % 5 == 0 ? 0.1 : 1.0);
        lo[i] = (float)(c - w); hi[i] = (float)(c + w);
        max_width = std::max(max_width, hi[i] - lo[i]);
        root.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
      }
      Strategy S = C.S;
      S.epsilon = (float)(max_width * (0.04 + 0.08 * u01(gen)));
      std::vector<std::vector<double>> samples;
      for(int s = 0; s < 3000; ++s) {
        std::vector<double> x(n0);
        for(int i = 0; i < n0; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(gen); }
        samples.push_back(eval(net, x));
      }
      const LayerInfo& O = net.layers[net.output_layer];
      const int y0 = O.base, y1 = O.base + 1;
      std::vector<double> ys;
      for(auto& v : samples) { ys.push_back(v[y0]); }
      std::sort(ys.begin(), ys.end());
      /** `Y0 <= c`: below every sample (often unsat), or at a low quantile (sat, with few solutions). */
      const double q = (t % 3 == 0) ? -0.02 : (t % 3 == 1 ? 0.002 : 0.05);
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

      Propagator propagate(net, prop, C.sym, false);
      for(int power : {0, 1, 3}) {
        InputSearch search(propagate, S, n0, power, root);
        const Answer a = search.solve(root);
        std::fesetround(FE_TONEAREST);
        if(power == 0) {
          ++answers[a];
          nodes += search.nodes;
        }
        if(a == UNSAT && has_solution) {
          if(unsound < 5) { printf("  UNSOUND: instance %d answered unsat with a sampled solution\n", t); }
          ++unsound;
        }
        if(a == SAT) {
          const auto v = eval(net, search.point);
          const double tol = 1e-4 * (1.0 + std::fabs((double)c0));
          if(!is_solution(v, tol)) {
            if(bad_points < 5) { printf("  BAD POINT: instance %d, Y0 = %.9g > %.9g\n", t, v[y0], (double)c0); }
            ++bad_points;
          }
        }
        const ReplayResult k = kernel_replay(net, propagate, root, S, power, 200000);
        std::fesetround(FE_TONEAREST);
        ++replays;
        uass_mismatches += k.uass_mismatches;
        cutoffs += k.answer == CUTOFF;
        if(k.answer != a) {
          if(replay_diff < 5) { printf("  REPLAY: instance %d, -sub %d: the kernel answers %s, the search %s\n", t, power, names[k.answer], names[a]); }
          ++replay_diff;
        }
        if(k.answer == UNSAT && has_solution) { ++unsound; }
        if(k.answer == SAT && !is_solution(eval(net, k.point), 1e-4 * (1.0 + std::fabs((double)c0)))) { ++bad_points; }
      }
    }
    printf("== %s: %d instances (%ld with a sampled solution): sat %ld, unsat %ld, unknown %ld, node limit %ld; nodes %ld\n",
      C.name, instances, with_solution, answers[SAT], answers[UNSAT], answers[UNKNOWN], answers[CUTOFF], nodes);
    printf("   unsound unsat: %ld, sat points that are not solutions: %ld, kernel replays: %ld (%ld with another answer, %ld at the node limit), is_uass mismatches: %ld\n",
      unsound, bad_points, replays, replay_diff, cutoffs, uass_mismatches);
    failures += unsound != 0 || bad_points != 0 || replay_diff != 0 || uass_mismatches != 0 || cutoffs != 0 || answers[CUTOFF] != 0;
  }
  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
