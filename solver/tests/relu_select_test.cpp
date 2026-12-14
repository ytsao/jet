// Copyright 2026 Yi-Nung Tsao
//
// Host test of the search of `-arch jet` with `-relu_order smear|abs` and `-split_on mixed`
// (`relu_select_split` of `jet_dive_and_solve.hpp`, `jet_jacobian.hpp`, `jet_abs.hpp`), with the real lala
// types and the propagation of JET (`search_replay_common.hpp`, `input_split_replay.hpp`).
//
// The loop of the kernel (as `kernel_replay` of `abs_search_test.cpp`) is replayed on one thread, `branch`
// choosing with `relu_select_split` (the lines of the kernel: the ReLUs of unknown phase and, with `mixed`,
// the inputs that can be bisected; the bounds of the pre-activations from the store, the last symbolic
// round and the backward contractor; the reverse pass with `gy`; the scores `-relu_score smear|gap`; the
// counts; `abs::select`; `push_relu_decision` or `push_decision`), then, when nothing is left, the split of
// the strategy (`-relu_leaf input` for `-split_on relu`). On random networks, input boxes, properties and
// epsilons, for every choice (smear and abs with several beta, std and cv, interval and relax, smear and
// gap; the interval propagation, the symbolic pass, the backward contractor), and 1, 2 and 8 subproblems,
// it checks that
//   1. no `unsat` is answered for a box where a sampled point satisfies the property (soundness);
//   2. every `sat` point satisfies the property when the network is evaluated in `double`;
//   3. the search stops (the node limit is not reached), and `uass::is_uass` holds exactly at the nodes
//      below an underapproximating decision;
//   4. `-relu_order abs -abs_beta 0` gives exactly the search of `-relu_order smear` (same answers, same
//      nodes): the restricted candidate list is then the ReLUs of maximum score, and both take the earliest;
//   5. the relaxed derivatives and the gap are used when asked for, and `mixed` splits both kinds of
//      variables.
// It prints the answers and nodes of each choice, with `-relu_order earliest` and the input split as
// references.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/relu_select_test.cpp -o relu_select_test
//   ./relu_select_test [instances=120] [seed=1]

#include "input_split_replay.hpp"
#include "jet_jacobian.hpp"
#include "jet_abs.hpp"
#include "relu_split.hpp"

struct RSel {
  int split_on = SPLIT_ON_RELU;      // SPLIT_ON_INPUT: the input split (reference)
  int order = RELU_ORDER_SMEAR;      // EARLIEST: relu_split::select (reference)
  int mixed_mode = JET_VAR_ABS;      // -jet_var_select with mixed
  int score = RELU_SCORE_SMEAR;
  int grad = ABS_GRAD_INTERVAL;
  double beta = 0.5;
  int psi = ABS_PSI_STD;
  bool dive_count = true;
};

struct Bounds {
  const NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
};

struct SelStats { long relax = 0, gap = 0, relus = 0, inputs = 0, fallbacks = 0; };

/** `relu_select_split` of the kernel, on one thread. Returns whether a decision was pushed. */
static bool relu_select_split(ReplayBlock& b, NStore& store, const Strategy& S, const Net& net, Propagator& prop,
  const std::vector<jet::jacobian::Row>& rows, const RSel& R, bool mixed, const std::vector<int>& relus,
  const std::vector<int>& relu_layer, const NStore& droot, const NStore& subroot, bool diving, SelStats& st)
{
  const int n0 = net.num_inputs();
  const int N = net.num_neurons;
  const int NR = (int)relus.size();
  const double epsilon = S.epsilon;
  const int start = b.next_unassigned_var;
  const bound_type tau = relu_split::jet_split_point<bound_type>();
  bool any = false;
  for(int i = 0; i < NR; ++i) { any = any || relu_split::is_candidate(store[relus[i]].lb().value(), store[relus[i]].ub().value(), tau); }
  for(int k = start; mixed && k < n0; ++k) { any = any || uass::splittable(store[k], epsilon); }
  if(!any) { return false; }
  std::vector<bound_type> smear(n0), glo(N), ghi(N), gy(N), plb(N), pub(N), score(n0 + N);
  SeqGroup g;
  Bounds bounds{store};
  const bool relax = R.grad == ABS_GRAD_RELAX;
  const bool sym_now = prop.sym && prop.forms_current && !prop.sym_pre.empty();
  const bool bwd_now = prop.bwd_current && !prop.bwd_values.empty();
  const bool gap = R.score == RELU_SCORE_GAP && (sym_now || bwd_now);
  if(relax || gap) {
    const bound_type* s_lb = sym_now ? prop.sym_pre.data() : nullptr;
    const bound_type* s_ub = sym_now ? prop.sym_pre.data() + N : nullptr;
    const bound_type* b_lb = nullptr;
    const bound_type* b_ub = nullptr;
    if(bwd_now) { const auto s = prop.scratch(); b_lb = s.p_lb; b_ub = s.p_ub; }
    jet::jacobian::preactivation<bound_type>(g, net, bounds, plb.data(), pub.data(), s_lb, s_ub, b_lb, b_ub);
  }
  int bad = 0;
  const bool ok = jet::jacobian::smear<bound_type>(g, net, bounds, rows, (int)rows.size(), glo.data(), ghi.data(),
    smear.data(), &bad, gy.data(), relax ? plb.data() : nullptr, relax ? pub.data() : nullptr);
  const int off = mixed ? n0 : 0;
  const int n = off + NR;
  std::vector<int> counts(n0 + N, 0);
  bool finite_scores = ok;
  for(int i = 0; i < NR; ++i) {
    const int v = relus[i];
    const bound_type lb = store[v].lb().value(), ub = store[v].ub().value();
    counts[off + i] = mixed ? 0 : relu_layer[i];
    if(!relu_split::is_candidate(lb, ub, tau)) { score[off + i] = 0; continue; }
    const bound_type m = gap ? jet::jacobian::relu_gap<bound_type>(plb[v], std::min(pub[v], ub)) : ub - lb;
    score[off + i] = gy[v] * m;
    if(!jet::jacobian::finite(score[off + i])) { finite_scores = false; }
  }
  if(mixed) {
    for(int k = 0; k < n0; ++k) { score[k] = smear[k] / bound_type{2}; }
    for(int i = 0; i < b.depth; ++i) {
      const AVar v = b.decisions[i].var;
      if(!v.is_untyped() && v.vid() < n0) { ++counts[v.vid()]; }
    }
    if(R.dive_count) {
      const NStore& ref = diving ? store : subroot;
      for(int k = 0; k < n0; ++k) {
        counts[k] += jet::abs::dive_bisections((double)droot[k].ub().value() - (double)droot[k].lb().value(),
          (double)ref[k].ub().value() - (double)ref[k].lb().value());
      }
    }
  }
  const int rule = mixed ? (R.mixed_mode == JET_VAR_SMEAR ? JET_VAR_SMEAR : JET_VAR_ABS)
    : (R.order == RELU_ORDER_SMEAR ? JET_VAR_SMEAR : JET_VAR_ABS);
  const int m = finite_scores ? rule : JET_VAR_MAXDOM;
  const int k = jet::abs::select(m, R.beta, R.psi, n, 0,
    [&](int i) {
      if(i < off) { return i >= start && uass::splittable(store[i], epsilon); }
      const int v = relus[i - off];
      return relu_split::is_candidate(store[v].lb().value(), store[v].ub().value(), tau);
    },
    [&](int i) {
      const int v = i < off ? i : relus[i - off];
      const double w = (double)store[v].ub().value() - (double)store[v].lb().value();
      return i < off ? w / 2 : w;
    },
    [&](int i) { return (double)score[i]; }, [&](int i) { return counts[i]; });
  assert(k < n);
  st.relax += relax;
  st.gap += gap;
  st.fallbacks += !finite_scores;
  if(k < off) {
    int first = start;
    while(first < n0 && !uass::splittable(store[first], epsilon)) { ++first; }
    b.next_unassigned_var = first;
    push_decision(b, store, S.val_order, k, S.epsilon);
    ++st.inputs;
  }
  else {
    const int v = relus[k - off];
    relu_split::push_relu_decision(b, AVar{AType{0}, v}, store[v].lb().value(), store[v].ub().value(), tau);
    ++st.relus;
  }
  return true;
}

struct ReplayResult {
  Answer answer;
  long nodes = 0;
  long uass_mismatches = 0;
  SelStats sel;
  std::vector<double> point;
};

/** `kernel_replay` of `abs_search_test.cpp`, `branch` as in the kernel with `-split_on relu|mixed`. */
static ReplayResult kernel_replay(const Net& net, Propagator& propagate, const NStore& root, const Strategy& S, int power,
  long node_limit, const RSel& R, const std::vector<jet::jacobian::Row>& rows, const std::vector<int>& relus,
  const std::vector<int>& relu_layer)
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
  const bound_type tau = relu_split::jet_split_point<bound_type>();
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
    if(R.split_on == SPLIT_ON_MIXED) {
      if(relu_select_split(b, store, S, net, propagate, rows, R, true, relus, relu_layer, root, root_store, diving, r.sel)) { return false; }
      return split(b, store, S, n0);
    }
    if(R.split_on == SPLIT_ON_RELU) {
      if(R.order == RELU_ORDER_SMEAR || R.order == RELU_ORDER_ABS) {
        if(relu_select_split(b, store, S, net, propagate, rows, R, false, relus, relu_layer, root, root_store, diving, r.sel)) { return false; }
      }
      else {
        const int pos = relu_split::select<bound_type>((int)relus.size(), R.order, tau,
          [&](int i, bound_type& lb, bound_type& ub) { lb = store[relus[i]].lb().value(); ub = store[relus[i]].ub().value(); });
        if(pos < (int)relus.size()) {
          const int v = relus[pos];
          relu_split::push_relu_decision(b, AVar{AType{0}, v}, store[v].lb().value(), store[v].ub().value(), tau);
          return false;
        }
      }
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
  const int instances = argc > 1 ? std::atoi(argv[1]) : 120;
  std::mt19937 rng(argc > 2 ? std::atoi(argv[2]) : 1);
  int failures = 0;
  const char* names[] = {"unsat", "sat", "unknown", "node limit"};
  /** `prop`: 0 interval, 1 symbolic, 2 backward (rows of the property), 3 symbolic and backward. */
  struct Config { const char* name; int prop; RSel R; };
  auto rs = [](int split_on, int order, int score = RELU_SCORE_SMEAR, int grad = ABS_GRAD_INTERVAL, double beta = 0.5,
    int psi = ABS_PSI_STD, int mixed_mode = JET_VAR_ABS) {
    RSel r; r.split_on = split_on; r.order = order; r.score = score; r.grad = grad; r.beta = beta; r.psi = psi;
    r.mixed_mode = mixed_mode; return r;
  };
  const int RL = SPLIT_ON_RELU, MX = SPLIT_ON_MIXED;
  const Config configs[] = {
    {"input split (anti_first_fail)", 0, rs(SPLIT_ON_INPUT, RELU_ORDER_EARLIEST)},
    {"relu earliest", 0, rs(RL, RELU_ORDER_EARLIEST)},
    {"relu smear (smear, interval)", 0, rs(RL, RELU_ORDER_SMEAR)},
    {"relu abs beta 0 (smear, interval)", 0, rs(RL, RELU_ORDER_ABS, RELU_SCORE_SMEAR, ABS_GRAD_INTERVAL, 0.0)},
    {"relu abs beta 0.5 (smear, interval, std)", 0, rs(RL, RELU_ORDER_ABS)},
    {"relu abs beta 0.5 (smear, interval, cv)", 0, rs(RL, RELU_ORDER_ABS, RELU_SCORE_SMEAR, ABS_GRAD_INTERVAL, 0.5, ABS_PSI_CV)},
    {"relu abs beta 10 (smear, interval)", 0, rs(RL, RELU_ORDER_ABS, RELU_SCORE_SMEAR, ABS_GRAD_INTERVAL, 10.0)},
    {"relu abs beta 0.5 (smear, relax)", 0, rs(RL, RELU_ORDER_ABS, RELU_SCORE_SMEAR, ABS_GRAD_RELAX)},
    {"mixed smear (smear, interval)", 0, rs(MX, RELU_ORDER_EARLIEST, RELU_SCORE_SMEAR, ABS_GRAD_INTERVAL, 0.5, ABS_PSI_STD, JET_VAR_SMEAR)},
    {"mixed abs (smear, interval)", 0, rs(MX, RELU_ORDER_EARLIEST)},
    {"mixed abs (smear, relax)", 0, rs(MX, RELU_ORDER_EARLIEST, RELU_SCORE_SMEAR, ABS_GRAD_RELAX)},
    {"symbolic: relu earliest", 1, rs(RL, RELU_ORDER_EARLIEST)},
    {"symbolic: relu smear (smear, interval)", 1, rs(RL, RELU_ORDER_SMEAR)},
    {"symbolic: relu abs beta 0 (smear, interval)", 1, rs(RL, RELU_ORDER_ABS, RELU_SCORE_SMEAR, ABS_GRAD_INTERVAL, 0.0)},
    {"symbolic: relu abs (smear, interval)", 1, rs(RL, RELU_ORDER_ABS)},
    {"symbolic: relu abs (gap, interval)", 1, rs(RL, RELU_ORDER_ABS, RELU_SCORE_GAP)},
    {"symbolic: relu abs (gap, relax)", 1, rs(RL, RELU_ORDER_ABS, RELU_SCORE_GAP, ABS_GRAD_RELAX)},
    {"symbolic: mixed abs (gap, relax)", 1, rs(MX, RELU_ORDER_EARLIEST, RELU_SCORE_GAP, ABS_GRAD_RELAX)},
    {"backward: relu abs (gap, relax)", 2, rs(RL, RELU_ORDER_ABS, RELU_SCORE_GAP, ABS_GRAD_RELAX)},
    {"symbolic+backward: mixed abs (gap, interval)", 3, rs(MX, RELU_ORDER_EARLIEST, RELU_SCORE_GAP)},
  };
  const unsigned instance_seed = rng();
  /** The answers and nodes of `relu smear` per propagation, instance and number of subproblems (check 4). */
  std::vector<std::pair<Answer, long>> reference[4];
  for(const Config& C : configs) {
    std::mt19937 gen(instance_seed);
    long answers[4] = {0, 0, 0, 0}, nodes = 0, unsound = 0, bad_points = 0, with_solution = 0;
    long uass_mismatches = 0, cutoffs = 0, beta0_diff = 0;
    SelStats sel;
    const bool is_smear_ref = C.R.split_on == RL && C.R.order == RELU_ORDER_SMEAR && C.R.grad == ABS_GRAD_INTERVAL
      && C.R.score == RELU_SCORE_SMEAR;
    const bool is_beta0 = C.R.split_on == RL && C.R.order == RELU_ORDER_ABS && C.R.beta == 0.0;
    std::vector<std::pair<Answer, long>>& ref = reference[C.prop];
    if(is_smear_ref) { ref.clear(); }
    size_t ref_idx = 0;
    for(int t = 0; t < instances; ++t) {
      std::fesetround(FE_TONEAREST);
      const int n0 = 1 + (int)(gen() % 4);
      Net net = make_net(gen, n0, 2 + (int)(gen() % 5), 1 + (int)(gen() % 3), false, 2);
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
      Strategy S{VO::ANTI_FIRST_FAIL, LO::SPLIT, 0};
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
      std::vector<jet::jacobian::Row> rows;
      for(const NeuronLeq& c : prop.leqs) { rows.push_back(jet::jacobian::Row{c.x, c.y, 1.0f, -1.0f}); }
      rows.push_back(jet::jacobian::Row{y0, -1, 1.0f, 0.0f});
      std::vector<int> relus, relu_layer;
      for(int l = 1; l < net.num_layers(); ++l) {
        if(net.layers[l].has_relu) { for(int j = 0; j < net.layers[l].size; ++j) { relus.push_back(net.layers[l].base + j); relu_layer.push_back(l); } }
      }
      auto is_solution = [&](const std::vector<double>& v, double tol) {
        bool sol = v[y0] <= (double)c0 + tol;
        for(const NeuronLeq& c : prop.leqs) { sol = sol && v[c.x] - v[c.y] <= (double)c.k + tol; }
        return sol;
      };
      bool has_solution = false;
      for(auto& v : samples) { has_solution = has_solution || is_solution(v, 0.0); }
      with_solution += has_solution;
      Propagator propagate(net, prop, C.prop == 1 || C.prop == 3, false);
      propagate.keep_pre = true;
      NStore droot(root);
      if(C.prop >= 2) {
        propagate.backward = 1;
        propagate.bwd.rows = 2;
        NStore r2(root);
        propagate.set_root(r2);
      }
      for(int power : {0, 1, 3}) {
        const ReplayResult k = kernel_replay(net, propagate, droot, S, power, 200000, C.R, rows, relus, relu_layer);
        std::fesetround(FE_TONEAREST);
        if(power == 0) { ++answers[k.answer]; nodes += k.nodes; }
        uass_mismatches += k.uass_mismatches;
        cutoffs += k.answer == CUTOFF;
        sel.relax += k.sel.relax; sel.gap += k.sel.gap; sel.relus += k.sel.relus; sel.inputs += k.sel.inputs;
        sel.fallbacks += k.sel.fallbacks;
        if(k.answer == UNSAT && has_solution) {
          if(unsound < 5) { printf("  UNSOUND: instance %d, -sub %d answered unsat with a sampled solution\n", t, power); }
          ++unsound;
        }
        if(k.answer == SAT && !is_solution(eval(net, k.point), 1e-4 * (1.0 + std::fabs((double)c0)))) { ++bad_points; }
        if(is_smear_ref) { ref.push_back({k.answer, k.nodes}); }
        else if(is_beta0) {
          const auto& e = ref[ref_idx++];
          if(e.first != k.answer || e.second != k.nodes) {
            if(beta0_diff < 5) { printf("  BETA0: instance %d, -sub %d: %s in %ld nodes, smear %s in %ld nodes\n", t, power, names[k.answer], k.nodes, names[e.first], e.second); }
            ++beta0_diff;
          }
        }
      }
    }
    printf("== %s: %d instances (%ld with a sampled solution): sat %ld, unsat %ld, unknown %ld, node limit %ld; nodes %ld\n",
      C.name, instances, with_solution, answers[SAT], answers[UNSAT], answers[UNKNOWN], answers[CUTOFF], nodes);
    printf("   unsound unsat: %ld, sat points that are not solutions: %ld, at the node limit: %ld, is_uass mismatches: %ld\n",
      unsound, bad_points, cutoffs, uass_mismatches);
    const bool scored = C.R.split_on == MX || (C.R.split_on == RL && (C.R.order == RELU_ORDER_SMEAR || C.R.order == RELU_ORDER_ABS));
    if(scored) {
      printf("   choices: %ld ReLUs, %ld inputs; relaxed derivatives: %ld, gaps: %ld, fallbacks to the widest: %ld\n",
        sel.relus, sel.inputs, sel.relax, sel.gap, sel.fallbacks);
    }
    if(is_beta0) { printf("   different from relu smear: %ld\n", beta0_diff); }
    bool bad = unsound != 0 || bad_points != 0 || uass_mismatches != 0 || cutoffs != 0 || beta0_diff != 0;
    if(scored) {
      bad = bad || sel.relus == 0;
      if(C.R.grad == ABS_GRAD_RELAX) { bad = bad || sel.relax == 0; }
      if(C.R.score == RELU_SCORE_GAP && C.prop != 0) { bad = bad || sel.gap == 0; }
      if(C.R.split_on == MX) { bad = bad || sel.inputs == 0; }
    }
    failures += bad;
  }
  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
