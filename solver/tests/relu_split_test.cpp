// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-split_on relu` for `-arch jet` (`include/relu_split.hpp`), with the real lala types,
// the interval deduction of JET (`jet_affine_v2.hpp`, as `tests/jet_symbolic_test.cpp`) and the
// symbolic pass (`jet_symbolic.hpp`).
//
// The search of the GPU (`relu_split::branch` in `gpu_fbarebones_solve`) is replayed as a depth-first
// search with the same choices: the ReLU chosen by `relu_split::select` (the sequential version of
// the block reduction of `branch`), the children `y in [lb, tau]` then `y in [tau, ub]` with
// `tau = jet_split_point()`, and at a leaf (no ReLU of unknown phase):
//   * `-relu_leaf input`: the input split (`input_split_replay.hpp`) down to epsilon, then its
//     underapproximation;
//   * `-relu_leaf point`: the inputs fixed to points with the underapproximation of the value order
//     (`split`: all at their middle; `lb_split`, `ub_split`, `mid_split`, `mid_lb_split`,
//     `mid_ub_split`: one input at a time, chosen by the variable order with
//     `relu_split::select_input`, at the points of `relu_split::leaf_points`): a solution if the
//     propagation does not fail at a point, an unknown otherwise.
// The input split alone (`-split_on input`) runs on the same instances, for comparison.
// On random networks, input boxes and properties, for both ReLU orders, with and without the
// symbolic rounds (and `-jet_sym_clip_hidden`), and for both kinds of leaves, it checks that
//   1. no `unsat` is answered for a box where a sampled point satisfies the property (soundness);
//   2. every `sat` point satisfies the property when the network is evaluated in `double`
//      (up to a tolerance, the point being checked by the interval propagation);
//   3. the block reduction of `branch` (`relu_split::block_select`: per thread, shuffles within a
//      warp, then across the warps) chooses the same variable as `relu_split::select_best`, for the
//      ReLUs and for the inputs of a leaf (every variable order), on random domains with ties,
//      points and infinite bounds;
//   4. the loop of the kernel (`gpu_fbarebones_solve`: the dive to `2^sub` subproblems, the skipped
//      subtrees, the decisions pushed by `relu_split::push_relu_decision`, `push_leaf_decision`,
//      `uass::push_point_decision` and the input split (the functions of the kernel), the
//      backtracking with the ropes and the restore of the store and of the strategy from the root of
//      the subproblem), replayed on one thread, gives the
//      same answer as the depth-first search (whose stores are those of the kernel, see
//      `ReluSearch`), for several numbers of subproblems;
//   5. in that loop, `uass::is_uass` (`uass_depth`, maintained by `mark`, `backtrack` and `reset`)
//      holds at a node exactly when a decision of its path (or of the dive) underapproximates;
// and reports the answers and the number of nodes.
// With a third argument `backward` (`./relu_split_test 200 1 backward`), the same checks run with the
// backward contractor (`-jet_backward spec` and `all`, with `-jet_bwd_clip` and `-jet_bwd_et`,
// `jet_backward.hpp`) in the propagation of the nodes, from the bounds of the root computed first
// (`Propagator::set_root`, as `gpu_root_symbolic`), instead of the configurations above.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -I../cuda-battery/include
//     -I../lala-core/include -I../lala-interval/include -I../lala-power/include tests/relu_split_test.cpp
//     -o relu_split_test
//   ./relu_split_test [instances=200] [seed=1]

#include "input_split_replay.hpp"
#include <iterator>
#include <string>

// --------------------------------------------------------------- the search ---------------
/** The search once every ReLU has a phase: `-relu_leaf` (`mode`), and the strategy of the inputs
 * (`-var_order`, `-value_order`, and `-epsilon` as a fraction of the widest input of the root box). */
struct Leaf {
  int mode;
  VO var_order;
  LO val_order;
  double eps_frac;
};

static void input_dom(const NStore& st, int k, bound_type& lb, bound_type& ub) {
  lb = st[k].lb().value();
  ub = st[k].ub().value();
}

/** The search as a recursion. The propagation with the symbolic rounds does not always reach the same
 * fixpoint from two stores of the same box, so the stores of the nodes are those of the kernel: a left
 * child is its parent after propagation with the decision, the right child of a decision of the dive
 * also, and the right child of a decision below the dive (`power` decisions) is restored from the root
 * of the subproblem (the store at depth `power`, after propagation) with the decisions of its path. */
struct ReluSearch {
  const Net& net;
  Propagator& propagate;
  std::vector<int> relus;   // as GridData::relu_neurons
  int order;
  int leaf_mode;
  Strategy S;
  int power;
  long nodes = 0, unknown_leaves = 0, max_depth = 0;
  long node_limit = 20000;  // as `-cutnodes`: the search is stopped, the answer is `CUTOFF`.
  std::vector<double> point;
  NStore sub_root;
  std::vector<std::pair<int, local_itv>> path;  // the decisions of the current path below the dive

  /** `input_only`: no ReLU is split (`-split_on input`). */
  ReluSearch(const Net& net, Propagator& propagate, int order, int leaf_mode, Strategy S, int power, const NStore& root, bool input_only)
   : net(net), propagate(propagate), order(order), leaf_mode(leaf_mode), S(S), power(power), sub_root(root)
  {
    for(int l = 1; !input_only && l < net.num_layers(); ++l) {
      const LayerInfo& L = net.layers[l];
      if(L.has_relu) { for(int j = 0; j < L.size; ++j) { relus.push_back(L.base + j); } }
    }
  }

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
      r = combine(r, solve(std::move(child), depth + 1, under));
      if(depth >= power) { path.pop_back(); }
      if(r == SAT || r == CUTOFF) { return r; }
    }
    return r;
  }

  /** A node; `under`: a decision of its path fixes an input to a point (`uass.hpp`). */
  Answer solve(NStore st, int depth = 0, bool under = false) {
    if(++nodes > node_limit) { return CUTOFF; }
    max_depth = std::max<long>(max_depth, depth);
    propagate(st);
    if(st.is_bot()) {
      if(under) { ++unknown_leaves; return UNKNOWN; }
      return UNSAT;
    }
    const int n0 = net.num_inputs();
    bool all_points = true;
    for(int k = 0; k < n0; ++k) { all_points = all_points && st[k].lb().value() == st[k].ub().value(); }
    if(all_points) {
      point.resize(n0);
      for(int k = 0; k < n0; ++k) { point[k] = st[k].lb().value(); }
      return SAT;
    }
    if(depth == power) { st.copy_to(sub_root); }
    auto pt = [](bound_type p) { return local_itv(LB2(p), UB2(p)); };
    const bound_type tau = relu_split::jet_split_point<bound_type>();
    const int pos = relu_split::select<bound_type>((int)relus.size(), order, tau,
      [&](int i, bound_type& lb, bound_type& ub) { lb = st[relus[i]].lb().value(); ub = st[relus[i]].ub().value(); });
    if(pos < (int)relus.size()) {
      const int v = relus[pos];
      const bound_type lb = st[v].lb().value(), ub = st[v].ub().value();
      local_itv c[2] = {local_itv(LB2(lb), UB2(tau)), local_itv(LB2(tau), UB2(ub))};
      return children(st, depth, v, c, 2, under);
    }
    /** A leaf, `-relu_leaf input`: the input split. */
    if(leaf_mode == RELU_LEAF_INPUT) {
      const InputChoice ch = choose_input_children(st, S, n0);
      if(ch.num == 0) { return UNKNOWN; }  // nothing to branch on: the search is not exhaustive
      return children(st, depth, ch.var, ch.c, ch.num, under || ch.under);
    }
    /** A leaf, `-relu_leaf point`: every child is underapproximated. */
    if(!relu_split::fixes_one_input(S.val_order)) {
      bool unbounded = false;
      for(int k = 0; k < n0; ++k) {
        const bound_type l = st[k].lb().value(), u = st[k].ub().value();
        if(l == battery::limits<bound_type>::neg_inf() || u == battery::limits<bound_type>::inf()) { unbounded = true; }
        else if(l != u) { st.embed(k, pt(battery::midpoint(l, u))); }
      }
      local_itv c[1] = {unbounded ? local_itv::bot() : local_itv(LB2(st[0].lb().value()), UB2(st[0].ub().value()))};
      return children(st, depth, 0, c, 1, true);
    }
    const int k = relu_split::select_input<bound_type>(n0, S.var_order,
      [&](int i, bound_type& lb, bound_type& ub) { input_dom(st, i, lb, ub); });
    if(k == n0) {
      local_itv c[1] = {local_itv::bot()};
      return children(st, depth, 0, c, 1, true);
    }
    bound_type first, second;
    const int num = relu_split::leaf_points(S.val_order, st[k].lb().value(), st[k].ub().value(), first, second);
    local_itv c[2] = {pt(first), pt(second)};
    return children(st, depth, k, c, num, true);
  }
};

// --------------------------------------------------------------- the loop of the kernel ----
/** `gpu_fbarebones_solve` with `-split_on relu`, for one block and `2^power` subproblems, on one
 * thread (the loops over the threads become sequential). Returns the answer of the host
 * (`fbarebones_dive_and_solve`): sat if a solution is found, unknown if a leaf is unknown or the
 * search is not exhaustive, unsat. `uass_mismatches` counts the nodes where `uass::is_uass` differs
 * from the decisions of the path. `input_only`: no ReLU is split (`-split_on input`). */
static Answer kernel_replay(const Net& net, Propagator& propagate, const NStore& root, int order, int leaf_mode,
  const Strategy& S, int power, long& nodes, long node_limit, long& uass_mismatches, bool input_only)
{
  const bound_type tau = relu_split::jet_split_point<bound_type>();
  std::vector<int> relus;
  for(int l = 1; !input_only && l < net.num_layers(); ++l) {
    if(net.layers[l].has_relu) { for(int j = 0; j < net.layers[l].size; ++j) { relus.push_back(net.layers[l].base + j); } }
  }
  const int n0 = net.num_inputs();
  ReplayBlock b;
  NStore store(root), root_store(root);
  long solutions = 0, unknowns = 0;
  bool stop = false, exhaustive = true;
  /** The expected underapproximation: one flag per recorded decision, and the decisions of the dive. */
  std::vector<char> under(1 << 16, 0);
  bool dive_under = false;
  bool diving = false;
  auto expected_under = [&]() {
    bool e = dive_under;
    for(int d = 0; !diving && d < b.depth; ++d) { e = e || under[d]; }
    return e;
  };
  /** `propagate` of the kernel: the fixpoint, then the analysis. Returns `is_leaf_node`. */
  auto propagate_node = [&]() {
    uass_mismatches += uass::is_uass(b) != expected_under();
    propagate(store);
    if(++nodes > node_limit) { stop = true; }
    if(!store.is_bot()) {
      bool all_fixed = true;
      for(int k = 0; k < n0; ++k) { all_fixed = all_fixed && store[k].lb().value() == store[k].ub().value(); }
      if(all_fixed) { ++solutions; stop = true; return true; }
      return false;
    }
    if(uass::is_uass(b)) { ++unknowns; }
    return true;
  };
  /** `branch` of the kernel with `-split_on relu` (`relu_split::split_relu`, then `BlockData::split`
   * or `relu_split::fix_inputs`), on one thread. Returns whether the decision underapproximates. */
  auto branch = [&]() {
    const int pos = relu_split::select<bound_type>((int)relus.size(), order, tau,
      [&](int i, bound_type& lb, bound_type& ub) { lb = store[relus[i]].lb().value(); ub = store[relus[i]].ub().value(); });
    if(pos < (int)relus.size()) {
      const int v = relus[pos];
      relu_split::push_relu_decision(b, AVar{AType{0}, v}, store[v].lb().value(), store[v].ub().value(), tau);
      return false;
    }
    if(leaf_mode == RELU_LEAF_INPUT) {
      return split(b, store, S, n0);
    }
    if(relu_split::fixes_one_input(S.val_order)) {
      const int k = relu_split::select_input<bound_type>(n0, S.var_order,
        [&](int i, bound_type& lb, bound_type& ub) { input_dom(store, i, lb, ub); });
      if(k < n0) { relu_split::push_leaf_decision(b, S.val_order, AVar{AType{0}, k}, store[k].lb().value(), store[k].ub().value()); }
      else { uass::push_point_decision(b, AVar{AType{0}, 0}, FItv::bot()); }
      return true;
    }
    bool unbounded = false;
    for(int k = 0; k < n0; ++k) {
      const auto& dom = store[k];
      if(dom.lb().is_top() || dom.ub().is_top()) { unbounded = true; }
      else if(dom.lb().value() != dom.ub().value()) {
        const bound_type mid = battery::midpoint(dom.lb().value(), dom.ub().value());
        store.embed(AVar{AType{0}, k}, FItv(mid, mid));
      }
    }
    if(n0 == 0 || unbounded) { uass::push_point_decision(b, AVar{AType{0}, 0}, FItv::bot()); }
    else { uass::push_point_decision(b, AVar{AType{0}, 0}, FItv(store[0].lb().value(), store[0].ub().value())); }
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
        const bool u = branch();
        if(b.decisions[0].var.is_untyped()) {
          is_leaf_node = true;
          exhaustive = false;
        }
        else {
          dive_under = u || dive_under;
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
          const bool u = branch();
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
  if(stop && solutions == 0) { return CUTOFF; }
  return solutions > 0 ? SAT : ((unknowns > 0 || !exhaustive) ? UNKNOWN : UNSAT);
}

// --------------------------------------------------------------- the block reduction -------
/** `relu_split::block_select` for `threads` threads in warps of 32: each thread scans
 * `i = tid, tid + threads, ...`, then `__shfl_down_sync` within each warp (a lane whose source is
 * out of the warp keeps its own value), then thread 0 combines the first lane of every warp. */
template <class F>
static int block_select(int n, int threads, const F& candidate) {
  std::vector<float> score(threads, -INFINITY);
  std::vector<int> pos(threads, n);
  for(int t = 0; t < threads; ++t) {
    for(int i = t; i < n; i += threads) {
      float s;
      if(candidate(i, s) && relu_split::better(s, i, score[t], pos[t])) {
        score[t] = s;
        pos[t] = i;
      }
    }
  }
  for(int offset = 16; offset > 0; offset /= 2) {
    std::vector<float> s2(score);
    std::vector<int> p2(pos);
    for(int t = 0; t < threads; ++t) {
      const int lane = t % 32;
      const float os = lane + offset < 32 ? score[t + offset] : score[t];
      const int op = lane + offset < 32 ? pos[t + offset] : pos[t];
      if(relu_split::better(os, op, score[t], pos[t])) { s2[t] = os; p2[t] = op; }
    }
    score.swap(s2);
    pos.swap(p2);
  }
  float bs = score[0];
  int bp = pos[0];
  for(int w = 1; w < threads / 32; ++w) {
    if(relu_split::better(score[32 * w], pos[32 * w], bs, bp)) { bs = score[32 * w]; bp = pos[32 * w]; }
  }
  return bp;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const int instances = argc > 1 ? std::atoi(argv[1]) : 200;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  int failures = 0;

  /** 3. The block reduction, for the ReLUs and for the inputs of a leaf. */
  {
    long diffs = 0, cases = 0;
    std::uniform_real_distribution<float> u(-1, 1);
    const VO var_orders[] = {VO::INPUT_ORDER, VO::FIRST_FAIL, VO::ANTI_FIRST_FAIL, VO::SMALLEST, VO::LARGEST, VO::RANDOM, VO::GRA_ANTI_FIRST_FAIL};
    for(int c = 0; c < 20000; ++c) {
      const int n = 1 + (int)(rng() % 700);
      const float point = (c % 2) ? 0.0f : relu_split::jet_split_point<float>();
      std::vector<float> lbs(n), ubs(n);
      for(int i = 0; i < n; ++i) {
        float a = u(rng), b = u(rng);
        if(rng() % 4 == 0) { a = point; }               // no candidate
        if(rng() % 5 == 0) { a = -0.5f; b = 0.5f; }     // ties for `widest`
        if(rng() % 6 == 0) { b = a; }                   // a point: not an input to fix
        if(rng() % 50 == 0) { b = INFINITY; }
        if(rng() % 50 == 0) { a = -INFINITY; }
        lbs[i] = std::min(a, b); ubs[i] = std::max(a, b);
      }
      for(int order : {RELU_ORDER_EARLIEST, RELU_ORDER_WIDEST}) {
        const int seq = relu_split::select<float>(n, order, point, [&](int i, float& l, float& h) { l = lbs[i]; h = ubs[i]; });
        for(int threads : {32, 64, 256}) {
          ++cases;
          diffs += block_select(n, threads, [&](int i, float& s) {
            s = relu_split::score(order, lbs[i], ubs[i]);
            return relu_split::is_candidate(lbs[i], ubs[i], point);
          }) != seq;
        }
      }
      const VO vo = var_orders[c % 7];
      const int seq = relu_split::select_input<float>(n, vo, [&](int i, float& l, float& h) { l = lbs[i]; h = ubs[i]; });
      for(int threads : {32, 64, 256}) {
        ++cases;
        diffs += block_select(n, threads, [&](int i, float& s) {
          s = relu_split::input_score(vo, lbs[i], ubs[i]);
          return relu_split::is_fixable(lbs[i], ubs[i]);
        }) != seq;
      }
    }
    printf("block reduction: %ld cases, %ld different from the sequential selection\n", cases, diffs);
    failures += diffs != 0;
  }

  /** 1-2, 4-5. The search on random networks. */
  /** `input_only`: no ReLU is split (`-split_on input`), for comparison. */
  struct Config { const char* name; bool sym; bool clip; int order; Leaf leaf; bool input_only;
    /** `-jet_backward` (third argument `backward`): 0 off, 1 spec, 2 all; `-jet_bwd_clip`, `-jet_bwd_et`. */
    int backward = 0; bool bwd_clip = false; bool bwd_et = false; };
  const int IN = RELU_LEAF_INPUT, PT = RELU_LEAF_POINT;
  const Config configs[] = {
    {"relu + input leaves, intervals, earliest, anti_first_fail split, eps 0.2", false, false, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, false},
    {"relu + input leaves, symbolic + clip_hidden, earliest, anti_first_fail split, eps 0.2", true, true, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, false},
    {"relu + input leaves, symbolic + clip_hidden, widest, anti_first_fail mid_lb_split, eps 0.2", true, true, RELU_ORDER_WIDEST, {IN, VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0.2}, false},
    {"relu + input leaves, symbolic + clip_hidden, earliest, input_order split (no underapproximation), eps 0.2", true, true, RELU_ORDER_EARLIEST, {IN, VO::INPUT_ORDER, LO::SPLIT, 0.2}, false},
    {"relu + input leaves, symbolic + clip_hidden, earliest, anti_first_fail split, eps 0.05", true, true, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.05}, false},
    {"input only, intervals, anti_first_fail split, eps 0.2", false, false, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, true},
    {"input only, symbolic + clip_hidden, anti_first_fail split, eps 0.2", true, true, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, true},
    {"input only, symbolic + clip_hidden, anti_first_fail split, eps 0.05", true, true, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.05}, true},
    {"relu + point leaves, intervals, earliest, split", false, false, RELU_ORDER_EARLIEST, {PT, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0}, false},
    {"relu + point leaves, symbolic + clip_hidden, earliest, split", true, true, RELU_ORDER_EARLIEST, {PT, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0}, false},
    {"relu + point leaves, intervals, earliest, anti_first_fail mid_lb_split", false, false, RELU_ORDER_EARLIEST, {PT, VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0}, false},
    {"relu + point leaves, symbolic + clip_hidden, earliest, input_order mid_split", true, true, RELU_ORDER_EARLIEST, {PT, VO::INPUT_ORDER, LO::MID_SPLIT, 0}, false},
    {"relu + point leaves, symbolic + clip_hidden, earliest, first_fail lb_split", true, true, RELU_ORDER_EARLIEST, {PT, VO::FIRST_FAIL, LO::LB_SPLIT, 0}, false},
    {"relu + point leaves, symbolic + clip_hidden, widest, anti_first_fail mid_lb_split", true, true, RELU_ORDER_WIDEST, {PT, VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0}, false},
    {"relu + point leaves, symbolic + clip_hidden, earliest, smallest mid_ub_split", true, true, RELU_ORDER_EARLIEST, {PT, VO::SMALLEST, LO::MID_UB_SPLIT, 0}, false},
  };
  /** `./relu_split_test instances seed backward`: the configurations of `-jet_backward` instead. */
  const Config bwd_configs[] = {
    {"backward spec, relu + input leaves, intervals, earliest, anti_first_fail split, eps 0.2", false, false, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, false, 1, false, false},
    {"backward spec + clip, relu + input leaves, intervals, earliest, anti_first_fail split, eps 0.2", false, false, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, false, 1, true, false},
    {"backward all + clip + et, relu + input leaves, intervals, widest, anti_first_fail mid_lb_split, eps 0.2", false, false, RELU_ORDER_WIDEST, {IN, VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0.2}, false, 2, true, true},
    {"backward all + clip, symbolic + clip_hidden, relu + input leaves, earliest, anti_first_fail split, eps 0.05", true, true, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.05}, false, 2, true, false},
    {"backward spec + clip, input only, intervals, anti_first_fail split, eps 0.2", false, false, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.2}, true, 1, true, false},
    {"backward all + clip, input only, symbolic + clip_hidden, anti_first_fail split, eps 0.05", true, true, RELU_ORDER_EARLIEST, {IN, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0.05}, true, 2, true, false},
    {"backward spec + clip, relu + point leaves, intervals, earliest, split", false, false, RELU_ORDER_EARLIEST, {PT, VO::ANTI_FIRST_FAIL, LO::SPLIT, 0}, false, 1, true, false},
    {"backward all + clip + et, relu + point leaves, symbolic + clip_hidden, widest, anti_first_fail mid_lb_split", true, true, RELU_ORDER_WIDEST, {PT, VO::ANTI_FIRST_FAIL, LO::MID_LB_SPLIT, 0}, false, 2, true, true},
  };
  const bool use_backward = argc > 3 && std::string(argv[3]) == "backward";
  /** The same instances for every configuration, so that their answers can be compared. */
  const unsigned instance_seed = rng();
  const Config* config_begin = use_backward ? std::begin(bwd_configs) : std::begin(configs);
  const Config* config_end = use_backward ? std::end(bwd_configs) : std::end(configs);
  for(const Config* cp = config_begin; cp != config_end; ++cp) {
    const Config& C = *cp;
    std::mt19937 gen(instance_seed);
    long replays = 0, replay_diff = 0, uass_mismatches = 0;
    long answers[4] = {0, 0, 0, 0}, nodes = 0, unsound = 0, bad_points = 0, with_solution = 0, depth = 0;
    for(int t = 0; t < instances; ++t) {
      std::fesetround(FE_TONEAREST);
      const int n0 = 2 + (int)(gen() % 4);
      Net net = make_net(gen, n0, 3 + (int)(gen() % 5), 2 + (int)(gen() % 2), (t % 2) == 1, 2 + (int)(gen() % 2));
      std::uniform_real_distribution<double> uc(-1, 1), uw(0.05, 0.5), u01(0, 1);
      std::vector<double> lo(n0), hi(n0);
      NStore root(AType{0}, net.num_neurons);
      double max_width = 0;
      for(int i = 0; i < n0; ++i) {
        const double c = uc(gen), w = uw(gen);
        lo[i] = (float)(c - w); hi[i] = (float)(c + w);
        max_width = std::max(max_width, hi[i] - lo[i]);
        root.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
      }
      const Strategy S{C.leaf.var_order, C.leaf.val_order, (float)(C.leaf.eps_frac * max_width)};
      std::vector<std::vector<double>> samples;
      for(int s = 0; s < 4000; ++s) {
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
      const double q = (t % 3 == 0) ? -0.02 : (t % 3 == 1 ? 0.0005 : 0.05);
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

      Propagator propagate(net, prop, C.sym, C.clip);
      if(C.backward != 0) {
        propagate.backward = C.backward;
        propagate.bwd.clip = C.bwd_clip;
        propagate.bwd.et = C.bwd_et;
        propagate.bwd.rows = 2 + 2 * (t % 4);
        /** The root of the disjunct, as `gpu_root_symbolic`: its bounds of the pre-activations. */
        NStore r = root;
        propagate.set_root(r);
        std::fesetround(FE_TONEAREST);
      }
      for(int power : {0, 1, 3}) {
        ReluSearch search(net, propagate, C.order, C.leaf.mode, S, power, root, C.input_only);
        const Answer a = search.solve(root);
        std::fesetround(FE_TONEAREST);
        if(power == 0) {
          ++answers[a];
          nodes += search.nodes;
          depth = std::max(depth, search.max_depth);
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
        /** 4-5. The loop of the kernel gives the same answer, and the same underapproximated nodes. */
        long knodes = 0;
        const Answer k = kernel_replay(net, propagate, root, C.order, C.leaf.mode, S, power, knodes, 200000, uass_mismatches, C.input_only);
        std::fesetround(FE_TONEAREST);
        ++replays;
        if(k != a && k != CUTOFF && a != CUTOFF) {
          if(replay_diff < 5) { printf("  REPLAY: instance %d, -sub %d: the kernel answers %d, the search %d\n", t, power, (int)k, (int)a); }
          ++replay_diff;
        }
      }
    }
    printf("== %s: %d instances (%ld with a sampled solution): sat %ld, unsat %ld, unknown %ld, node limit %ld; nodes %ld (max depth %ld)\n",
      C.name, instances, with_solution, answers[SAT], answers[UNSAT], answers[UNKNOWN], answers[CUTOFF], nodes, depth);
    printf("   unsound unsat: %ld, sat points that are not solutions: %ld, kernel replays: %ld (%ld with another answer), is_uass mismatches: %ld\n",
      unsound, bad_points, replays, replay_diff, uass_mismatches);
    failures += unsound != 0 || bad_points != 0 || replay_diff != 0 || uass_mismatches != 0;
  }
  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
