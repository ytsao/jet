// Copyright 2026 Yi-Nung Tsao
//
// Host test of the search of `-arch jet` with `-jet_var_select` (`include/jet_abs.hpp`,
// `var_select_split` of `jet_dive_and_solve.hpp`), with the real lala types and the propagation of JET
// (`search_replay_common.hpp`, `input_split_replay.hpp`).
//
// The loop of the kernel (`gpu_fbarebones_solve`, as `kernel_replay` of `uass_search_test.cpp`) is replayed
// on one thread, `branch` choosing the input with `var_select_split` (the lines of the kernel: the
// candidates `uass::splittable` from `next_unassigned_var`, the smear from the symbolic forms of the node
// with `-abs_grad relax` or from the interval Jacobian, the bisections of the branch counted on the
// decisions of the path plus those of the dive estimated from the widths, `abs::select`, `push_decision`),
// and falling back to `split` when no input can be bisected. On random networks, input boxes, properties
// and epsilons, for every choice (maxdom, rr, smear and abs with several beta, std and cv, interval and
// relax, with and without the dive count), and 1, 2 and 8 subproblems, it checks that
//   1. no `unsat` is answered for a box where a sampled point satisfies the property (soundness);
//   2. every `sat` point satisfies the property when the network is evaluated in `double`;
//   3. the search stops (the node limit is not reached), and `uass::is_uass` holds exactly at the nodes
//      below an underapproximating decision;
//   4. `maxdom` gives exactly the search of `-var_order anti_first_fail` (same answers, same nodes): both
//      take the widest input, the lowest index first.
// It prints the answers and nodes of each choice.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/abs_search_test.cpp -o abs_search_test
//   ./abs_search_test [instances=150] [seed=1]

#include "input_split_replay.hpp"
#include "jet_jacobian.hpp"
#include "jet_abs.hpp"

struct VarSelect {
  int mode = JET_VAR_DEFAULT;
  double beta = 0.5;
  int psi = ABS_PSI_STD;
  int grad = ABS_GRAD_INTERVAL;
  bool dive_count = true;
};

struct Bounds {
  const NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
};

/** `var_select_split` of the kernel, on one thread. `droot`: the root of the disjunct; `subroot`: the root
 * of the subproblem (unused while `diving`). Returns whether a decision was pushed. */
static bool var_select_split(ReplayBlock& b, NStore& store, const Strategy& S, const Net& net, Propagator& prop,
  const std::vector<jet::jacobian::Row>& rows, const VarSelect& V, const NStore& droot, const NStore& subroot,
  bool diving, long& relax_used)
{
  const int n0 = net.num_inputs();
  const double epsilon = S.epsilon;
  const int start = b.next_unassigned_var;
  bool any = false;
  for(int k = start; k < n0; ++k) { any = any || uass::splittable(store[k], epsilon); }
  if(!any) { return false; }
  std::vector<bound_type> glo(net.num_neurons), ghi(net.num_neurons), smear(n0, 0);
  bool smear_ok = true;
  if(V.mode == JET_VAR_SMEAR || V.mode == JET_VAR_ABS) {
    smear_ok = false;
    if(V.grad == ABS_GRAD_RELAX && prop.sym) {
      const int* form_row = prop.layer_row.data();
      bool relax_ok = true;
      for(const auto& r : rows) {
        if(jet::candidates::output_row(net, form_row, r.x) < 0 || (r.y >= 0 && jet::candidates::output_row(net, form_row, r.y) < 0)) { relax_ok = false; }
      }
      if(relax_ok) {
        bool bad = false;
        for(int k = 0; k < n0; ++k) {
          bound_type m = 0;
          for(const auto& r : rows) {
            const int rx = jet::candidates::output_row(net, form_row, r.x);
            bound_type c;
            if(r.y >= 0) {
              const int ry = jet::candidates::output_row(net, form_row, r.y);
              c = jet::candidates::coef_mid<bound_type>(prop.forms.data(), prop.layout, n0, prop.rows, rx, false, k)
                - jet::candidates::coef_mid<bound_type>(prop.forms.data(), prop.layout, n0, prop.rows, ry, true, k);
              c = c < 0 ? -c : c;
            }
            else {
              const bound_type a = jet::candidates::coef_mid<bound_type>(prop.forms.data(), prop.layout, n0, prop.rows, rx, false, k);
              const bound_type bb = jet::candidates::coef_mid<bound_type>(prop.forms.data(), prop.layout, n0, prop.rows, rx, true, k);
              c = std::max(a < 0 ? -a : a, bb < 0 ? -bb : bb);
            }
            m = std::max(m, c);
          }
          const bound_type v = m * (store[k].ub().value() - store[k].lb().value());
          if(!jet::jacobian::finite(v)) { bad = true; }
          smear[k] = v;
        }
        smear_ok = !bad;
        relax_used += smear_ok;
      }
    }
    if(!smear_ok) {
      SeqGroup g;
      Bounds bounds{store};
      int bad = 0;
      smear_ok = jet::jacobian::smear<bound_type>(g, net, bounds, rows, (int)rows.size(), glo.data(), ghi.data(), smear.data(), &bad);
    }
  }
  std::vector<int> counts(n0, 0);
  if(V.mode == JET_VAR_RR || V.mode == JET_VAR_ABS) {
    for(int i = 0; i < b.depth; ++i) {
      const AVar v = b.decisions[i].var;
      if(!v.is_untyped() && v.vid() < n0) { ++counts[v.vid()]; }
    }
    if(V.dive_count) {
      const NStore& ref = diving ? store : subroot;
      for(int k = 0; k < n0; ++k) {
        counts[k] += jet::abs::dive_bisections(
          (double)droot[k].ub().value() - (double)droot[k].lb().value(),
          (double)ref[k].ub().value() - (double)ref[k].lb().value());
      }
    }
  }
  const bool fallback = (V.mode == JET_VAR_SMEAR || V.mode == JET_VAR_ABS) && !smear_ok;
  const int m = fallback ? JET_VAR_MAXDOM : V.mode;
  const int k = jet::abs::select(m, V.beta, V.psi, n0, start,
    [&](int i) { return uass::splittable(store[i], epsilon); },
    [&](int i) { return (double)store[i].ub().value() - (double)store[i].lb().value(); },
    [&](int i) { return (double)smear[i]; },
    [&](int i) { return counts[i]; });
  assert(k < n0);
  int first = start;
  while(first < n0 && !uass::splittable(store[first], epsilon)) { ++first; }
  b.next_unassigned_var = first;
  push_decision(b, store, S.val_order, k, S.epsilon);
  return true;
}

struct ReplayResult {
  Answer answer;
  long nodes = 0;
  long uass_mismatches = 0;
  long relax_used = 0;
  std::vector<double> point;
};

/** `kernel_replay` of `uass_search_test.cpp`, `branch` with `-jet_var_select` (`V.mode != JET_VAR_DEFAULT`). */
static ReplayResult kernel_replay(const Net& net, Propagator& propagate, const NStore& root, const Strategy& S, int power,
  long node_limit, const VarSelect& V, const std::vector<jet::jacobian::Row>& rows)
{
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
  auto branch = [&]() {
    if(V.mode != JET_VAR_DEFAULT && var_select_split(b, store, S, net, propagate, rows, V, root, root_store, diving, r.relax_used)) {
      return false;
    }
    return split(b, store, S, n0);
  };
  const size_t num_subproblems = size_t{1} << power;
  size_t next_subproblem = 1;
  size_t subproblem_idx = 0;
  while(subproblem_idx < num_subproblems && !stop) {
    b.current_strategy = 0;
    b.next_unassigned_var = 0;
    b.depth = 0;
    uass::reset(b);
    dive_under = false;
    root.copy_to(store);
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
      const size_t next_idx = ((subproblem_idx >> remaining_depth) + size_t{1}) << remaining_depth;
      next_subproblem = std::max(next_subproblem, next_idx);
    }
    else if(!stop) {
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
    subproblem_idx = next_subproblem++;
  }
  if(solutions > 0) { r.answer = SAT; }
  else if(r.nodes >= node_limit) { r.answer = CUTOFF; }
  else if(unknowns > 0 || !exhaustive) { r.answer = UNKNOWN; }
  else { r.answer = UNSAT; }
  return r;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const int instances = argc > 1 ? std::atoi(argv[1]) : 150;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  int failures = 0;
  const char* names[] = {"unsat", "sat", "unknown", "node limit"};
  struct Config { const char* name; bool sym; LO val_order; VarSelect V; };
  auto vs = [](int mode, double beta = 0.5, int psi = ABS_PSI_STD, int grad = ABS_GRAD_INTERVAL, bool dive = true) {
    VarSelect v; v.mode = mode; v.beta = beta; v.psi = psi; v.grad = grad; v.dive_count = dive; return v;
  };
  const Config configs[] = {
    {"default (anti_first_fail), split", false, LO::SPLIT, vs(JET_VAR_DEFAULT)},
    {"maxdom, split", false, LO::SPLIT, vs(JET_VAR_MAXDOM)},
    {"rr, split", false, LO::SPLIT, vs(JET_VAR_RR)},
    {"rr without the dive count, split", false, LO::SPLIT, vs(JET_VAR_RR, 0.5, ABS_PSI_STD, ABS_GRAD_INTERVAL, false)},
    {"smear (interval), split", false, LO::SPLIT, vs(JET_VAR_SMEAR)},
    {"abs beta 0 (interval, std), split", false, LO::SPLIT, vs(JET_VAR_ABS, 0.0)},
    {"abs beta 0.5 (interval, std), split", false, LO::SPLIT, vs(JET_VAR_ABS, 0.5)},
    {"abs beta 10 (interval, std), split", false, LO::SPLIT, vs(JET_VAR_ABS, 10.0)},
    {"abs beta 0.5 (interval, cv), split", false, LO::SPLIT, vs(JET_VAR_ABS, 0.5, ABS_PSI_CV)},
    {"abs beta 0.5 (interval, std), mid_lb_split", false, LO::MID_LB_SPLIT, vs(JET_VAR_ABS, 0.5)},
    {"symbolic: default (anti_first_fail), split", true, LO::SPLIT, vs(JET_VAR_DEFAULT)},
    {"symbolic: maxdom, split", true, LO::SPLIT, vs(JET_VAR_MAXDOM)},
    {"symbolic: abs beta 0.5 (interval, std), split", true, LO::SPLIT, vs(JET_VAR_ABS, 0.5)},
    {"symbolic: abs beta 0.5 (relax, std), split", true, LO::SPLIT, vs(JET_VAR_ABS, 0.5, ABS_PSI_STD, ABS_GRAD_RELAX)},
    {"symbolic: smear (relax), split", true, LO::SPLIT, vs(JET_VAR_SMEAR, 0.5, ABS_PSI_STD, ABS_GRAD_RELAX)},
  };
  const unsigned instance_seed = rng();
  /** The answers and nodes of `default` per instance and number of subproblems, for check 4. */
  std::vector<std::pair<Answer, long>> reference[2];
  for(const Config& C : configs) {
    std::mt19937 gen(instance_seed);
    long answers[4] = {0, 0, 0, 0}, nodes = 0, unsound = 0, bad_points = 0, with_solution = 0;
    long uass_mismatches = 0, cutoffs = 0, relax_used = 0, maxdom_diff = 0;
    const bool is_default = C.V.mode == JET_VAR_DEFAULT;
    std::vector<std::pair<Answer, long>>& ref = reference[C.sym ? 1 : 0];
    if(is_default) { ref.clear(); }
    size_t ref_idx = 0;
    for(int t = 0; t < instances; ++t) {
      std::fesetround(FE_TONEAREST);
      const int n0 = 1 + (int)(gen() % 4);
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
      Strategy S{VO::ANTI_FIRST_FAIL, C.val_order, 0};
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
      /** The rows of the Jacobian, as `install_disjuncts`: the comparisons, then the outputs with a bound. */
      std::vector<jet::jacobian::Row> rows;
      for(const NeuronLeq& c : prop.leqs) { rows.push_back(jet::jacobian::Row{c.x, c.y, 1.0f, -1.0f}); }
      rows.push_back(jet::jacobian::Row{y0, -1, 1.0f, 0.0f});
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
        const ReplayResult k = kernel_replay(net, propagate, root, S, power, 200000, C.V, rows);
        std::fesetround(FE_TONEAREST);
        if(power == 0) { ++answers[k.answer]; nodes += k.nodes; }
        uass_mismatches += k.uass_mismatches;
        cutoffs += k.answer == CUTOFF;
        relax_used += k.relax_used;
        if(k.answer == UNSAT && has_solution) {
          if(unsound < 5) { printf("  UNSOUND: instance %d, -sub %d answered unsat with a sampled solution\n", t, power); }
          ++unsound;
        }
        if(k.answer == SAT && !is_solution(eval(net, k.point), 1e-4 * (1.0 + std::fabs((double)c0)))) { ++bad_points; }
        if(is_default) { ref.push_back({k.answer, k.nodes}); }
        else if(C.V.mode == JET_VAR_MAXDOM && C.val_order == LO::SPLIT) {
          const auto& e = ref[ref_idx++];
          if(e.first != k.answer || e.second != k.nodes) {
            if(maxdom_diff < 5) { printf("  MAXDOM: instance %d, -sub %d: %s in %ld nodes, anti_first_fail %s in %ld nodes\n", t, power, names[k.answer], k.nodes, names[e.first], e.second); }
            ++maxdom_diff;
          }
        }
      }
    }
    printf("== %s: %d instances (%ld with a sampled solution): sat %ld, unsat %ld, unknown %ld, node limit %ld; nodes %ld\n",
      C.name, instances, with_solution, answers[SAT], answers[UNSAT], answers[UNKNOWN], answers[CUTOFF], nodes);
    printf("   unsound unsat: %ld, sat points that are not solutions: %ld, at the node limit: %ld, is_uass mismatches: %ld%s",
      unsound, bad_points, cutoffs, uass_mismatches, C.V.grad == ABS_GRAD_RELAX ? "" : "\n");
    if(C.V.grad == ABS_GRAD_RELAX) { printf(", smears from the forms: %ld\n", relax_used); }
    if(C.V.mode == JET_VAR_MAXDOM) { printf("   different from anti_first_fail: %ld\n", maxdom_diff); }
    failures += unsound != 0 || bad_points != 0 || uass_mismatches != 0 || cutoffs != 0 || maxdom_diff != 0
      || (C.V.grad == ABS_GRAD_RELAX && relax_used == 0);
  }
  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
