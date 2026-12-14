// Copyright 2026 Yi-Nung Tsao
//
// Host test of `-under scip -scip_mode race` (`jet_dive_and_solve.hpp`: `scip_offer`, `race_closed`,
// `race_leave`, the reconciliation at the end of the solving; `jet_scip.hpp`: the proof mode), with SCIP in
// exact mode and the real lala types and propagation of JET (`search_replay_common.hpp`).
//
// The loop of the kernel is replayed on one thread (as `kernel_replay` of `relu_select_test.cpp`, with the
// input split and an underapproximation at the epsilon-boxes, so that some leaves are unknown). After the
// propagation of a node, the node is sent as in `scip_offer` (the first of its path with at most
// `max_unstable` ReLUs of unknown phase): SCIP solves it at once (`solve_node`, proof mode), and its answer
// is delivered `delay` nodes later, as the asynchronous answer of a worker. With `race`, a node whose
// answer is `closed` ends the search of its subtree (`race_closed`: the node becomes a leaf, the unknown
// leaves found under it are not counted), a subtree left before the answer is cancelled (no unknown leaf)
// or recorded with its unknown leaves (`race_leave`), and the records whose node was closed are not counted
// at the end; a `found` answer stops the search with `sat`. The nodes sent have at most 20 or 2 ReLUs of
// unknown phase (2: deeper nodes, closer to the unknown leaves). For every instance, `observe` (no pruning) and
// `race` with the delays 0, 3 and a delay larger than the search (every answer arrives at the end), and
// 1 and 4 subproblems, it checks that
//   1. no `unsat` is answered for a box where a sampled point satisfies the property (soundness);
//   2. every `sat` point satisfies the property when the network is evaluated in `double` (a leaf point is a
//      solution only if it does, as the strict test of the leaves; otherwise the leaf is unknown);
//   3. `race` gives the answer of `observe`, except `unknown` that may become `unsat` (and `sat` found by
//      SCIP where `observe` finds `sat` too or ends `unknown`);
//   4. the search stops, and with the delay 0 some subtrees are pruned, with the large delay some records
//      are reconciled.
// With `-scip_at leaf` (`leaf`, race with the delays 0 and large), only the epsilon-boxes are sent
// (`uass::epsilon_node`: no input can be bisected, as in `scip_offer`); it checks 1 to 3 against `observe`,
// that every node sent is an epsilon-box, and that some unknown answers of `observe` become `unsat` (the
// unknown leaves are decided by SCIP).
//
// Build (from the turbo root, as `scip_under_test.cpp`, SCIP 10 with exact solving in $SCIP):
//   clang++ -std=c++20 -O2 -frounding-math -pthread -DJET_WITH_SCIP -DCUDA_THREADS_PER_BLOCK=256
//     -Iinclude -Itests -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include
//     -I../lala-power/include -I$SCIP/include tests/scip_race_test.cpp -o scip_race_test
//     -L$SCIP/lib -lscip -Wl,-rpath,$SCIP/lib
//   ./scip_race_test [instances=60] [seed=1]

#include <map>
#include <functional>
#include "input_split_replay.hpp"
#include "relu_split.hpp"
#include "jet_scip.hpp"

using namespace jet::scip_under;

struct RaceOptions { bool race = true; long delay = 0; int max_unstable = 20; bool leaf = false; };

struct RaceResult {
  Answer answer;
  long nodes = 0, sent = 0, pruned = 0, cancelled = 0, recorded = 0, reconciled = 0, uass_mismatches = 0;
  /** `leaf`: the nodes sent whose input box could still be split (none expected). */
  long leaf_bad = 0;
  long unknowns_removed = 0;
  bool found_by_scip = false;
  std::vector<double> point;
  /** The input boxes of the nodes closed by SCIP. */
  std::vector<std::vector<float>> closed_boxes;
};

static RaceResult race_replay(const Net& net, Propagator& propagate, const NStore& root, const Strategy& S, int power,
  long node_limit, const Region& region, const RaceOptions& R, const std::function<bool(const std::vector<double>&)>& strict)
{
  RaceResult r;
  const int n0 = net.num_inputs();
  const int N = net.num_neurons;
  ReplayBlock b;
  NStore store(root), root_store(root);
  long solutions = 0, unknowns = 0;
  bool stop = false, exhaustive = true;
  std::vector<char> under(1 << 16, 0);
  bool dive_under = false, diving = false;
  Options opt; opt.time_limit = 30.0; opt.margin = 1e-6; opt.prove = true;
  /** The points of SCIP rounded to floats and checked by the strict test, so that `sat` points are checked
   * here in `double` (the exact points of `-scip_cex exact` are checked by `scip_under_test.cpp`). */
  opt.exact_cex = false;
  std::atomic<bool> no_cancel{false};
  /** The answers of SCIP: ticket -> (status, node count at which it is delivered). */
  std::map<unsigned long long, std::pair<Status, long>> answers;
  std::map<unsigned long long, Status> delivered;
  std::set<unsigned long long> cancelled;
  std::vector<std::pair<unsigned long long, long>> records;
  unsigned long long next_ticket = 0;
  int scip_depth = -1;
  unsigned long long scip_ticket = 0;
  long unknowns_at_send = 0, unknowns_node_start = 0;
  bool exhaustive_at_send = true;
  auto deliver = [&]() {
    for(auto& [t, a] : answers) {
      if(a.second <= r.nodes && !delivered.count(t)) {
        delivered[t] = a.first;
        if(a.first == FOUND && !stop) { stop = true; r.found_by_scip = true; ++solutions; }
      }
    }
  };
  auto race_leave = [&]() {
    if(!R.race || scip_depth < 0) { return; }
    const long delta = unknowns - unknowns_at_send;
    if(delta == 0) { cancelled.insert(scip_ticket); ++r.cancelled; }
    else { records.push_back({scip_ticket, delta}); ++r.recorded; }
    if(getenv("RACE_DEBUG")) { printf("    leave t=%llu delta %ld\n", scip_ticket, delta); }
  };
  auto expected_under = [&]() {
    bool e = dive_under;
    for(int d = 0; !diving && d < b.depth; ++d) { e = e || under[d]; }
    return e;
  };
  auto offer = [&]() {
    if(scip_depth >= 0 || store.is_bot()) { return; }
    /** `scip_offer`: with race, not below an underapproximating decision (SCIP would close the point, not
     * the box whose unknown leaf it stands for). */
    if(R.race && uass::is_uass(b)) { return; }
    std::vector<float> lb(N), ub(N);
    for(int i = 0; i < N; ++i) { lb[i] = store[i].lb().value(); ub[i] = store[i].ub().value(); }
    if(count_unstable(net, lb.data(), ub.data()) > R.max_unstable) { return; }
    /** `-scip_at leaf` (input split): only an epsilon-box. */
    if(R.leaf && !uass::epsilon_node(store, n0, S.epsilon)) { return; }
    if(R.leaf) {
      for(int k = 0; k < n0; ++k) { r.leaf_bad += uass::splittable(store[k], S.epsilon) ? 1 : 0; }
    }
    const unsigned long long t = next_ticket++;
    Result s = solve_node(net, region, lb.data(), ub.data(), opt, no_cancel);
    std::fesetround(FE_TONEAREST);
    if(getenv("RACE_DEBUG")) {
      printf("    offer t=%llu depth %d diving %d: %s box", t, b.depth, (int)diving, name_of_status(s.status));
      for(int k = 0; k < n0; ++k) { printf(" [%.6g, %.6g]", (double)lb[k], (double)ub[k]); }
      printf("\n");
    }
    answers[t] = {s.status, r.nodes + R.delay};
    if(s.status == CLOSED) {
      std::vector<float> box;
      for(int k = 0; k < n0; ++k) { box.push_back(lb[k]); box.push_back(ub[k]); }
      r.closed_boxes.push_back(box);
    }
    if(s.status == FOUND) {
      r.point.assign(s.lo.begin(), s.lo.begin() + n0);
    }
    ++r.sent;
    scip_depth = b.depth;
    scip_ticket = t;
    unknowns_at_send = unknowns_node_start;
    exhaustive_at_send = exhaustive;
  };
  auto propagate_node = [&]() {
    r.uass_mismatches += uass::is_uass(b) != expected_under();
    propagate(store);
    if(++r.nodes >= node_limit) { stop = true; exhaustive = false; }
    if(!store.is_bot()) {
      bool all_fixed = true;
      for(int k = 0; k < n0; ++k) { all_fixed = all_fixed && store[k].lb().value() == store[k].ub().value(); }
      if(all_fixed) {
        /** The strict test of the leaves (`-jet_leaf_check strict`): a point that fails it is unknown. */
        std::vector<double> x(n0);
        for(int k = 0; k < n0; ++k) { x[k] = store[k].lb().value(); }
        if(!strict(x)) { ++unknowns; return true; }
        ++solutions; stop = true;
        r.point = x;
        return true;
      }
      return false;
    }
    if(uass::is_uass(b)) {
      ++unknowns;
      if(getenv("RACE_DEBUG")) { printf("    unknown leaf (bot) at depth %d diving %d, scip_depth %d\n", b.depth, (int)diving, scip_depth); }
    }
    return true;
  };
  const size_t num_subproblems = size_t{1} << power;
  size_t next_subproblem = 1;
  size_t subproblem_idx = 0;
  while(subproblem_idx < num_subproblems && !stop) {
    b.current_strategy = 0;
    b.next_unassigned_var = 0;
    b.depth = 0;
    uass::reset(b);
    scip_depth = -1;
    dive_under = false;
    root.copy_to(store);
    diving = true;
    int remaining_depth = power;
    bool is_leaf_node = false;
    while(remaining_depth > 0 && !is_leaf_node && !stop) {
      unknowns_node_start = unknowns;
      is_leaf_node = propagate_node();
      if(is_leaf_node && !stop) { offer(); }
      if(!is_leaf_node) {
        const bool u = split(b, store, S, n0);
        if(b.decisions[0].var.is_untyped()) { is_leaf_node = true; exhaustive = false; }
        else {
          dive_under = dive_under || u;
          --remaining_depth;
          --b.depth;
          const size_t branch_idx = (subproblem_idx & (size_t{1} << remaining_depth)) >> remaining_depth;
          if(branch_idx == 1 && b.decisions[0].ropes[0] == b.decisions[0].ropes[1]) { is_leaf_node = true; }
          else { store.embed(b.decisions[0].var, b.decisions[0].children[branch_idx]); }
        }
      }
      deliver();
    }
    diving = false;
    if(is_leaf_node && !stop) {
      const size_t next_idx = ((subproblem_idx >> remaining_depth) + size_t{1}) << remaining_depth;
      next_subproblem = std::max(next_subproblem, next_idx);
    }
    else if(!stop) {
      while(!stop) {
        deliver();
        if(stop) { break; }
        /** `race_closed`. */
        bool pruned = false;
        if(R.race && scip_depth >= 0) {
          auto it = delivered.find(scip_ticket);
          if(it != delivered.end() && it->second == CLOSED) {
            b.depth = scip_depth;
            unknowns = unknowns_at_send;
            exhaustive = exhaustive_at_send;
            scip_depth = -1;
            ++r.pruned;
            pruned = true;
          }
        }
        unknowns_node_start = unknowns;
        bool is_leaf = pruned;
        if(!pruned) {
          is_leaf = propagate_node();
          if(!stop && !store.is_bot()) { offer(); }
          if(!is_leaf) {
            if(b.depth == 0) {
              store.copy_to(root_store);
              b.snapshot_root_strategy = b.current_strategy;
              b.snapshot_next_unassigned_var = b.next_unassigned_var;
            }
            const int depth_before_branch = b.depth;
            const bool u = split(b, store, S, n0);
            if(b.decisions[depth_before_branch].var.is_untyped()) { is_leaf = true; exhaustive = false; }
            else {
              under[depth_before_branch] = u;
              store.embed(b.decisions[b.depth-1].var, b.decisions[b.depth-1].next());
            }
          }
        }
        if(is_leaf) {
          if(b.depth == 0) { break; }
          b.depth = b.decisions[b.depth-1].ropes[b.decisions[b.depth-1].current_idx];
          if(b.depth == -1) { break; }
          root_store.copy_to(store);
          for(int i = 0; i < b.depth - 1; ++i) { store.embed(b.decisions[i].var, b.decisions[i].current()); }
          store.embed(b.decisions[b.depth-1].var, b.decisions[b.depth-1].next());
          uass::backtrack(b);
          if(scip_depth >= b.depth) { race_leave(); scip_depth = -1; }
          b.current_strategy = b.snapshot_root_strategy;
          b.next_unassigned_var = b.snapshot_next_unassigned_var;
        }
      }
    }
    if(!stop) { race_leave(); scip_depth = -1; }
    subproblem_idx = next_subproblem++;
  }
  /** The end of the solving: every answer arrives (the workers are waited for), then the reconciliation. */
  if(!stop) {
    r.nodes += 1L << 40;
    deliver();
    r.nodes -= 1L << 40;
  }
  if(R.race && solutions == 0) {
    for(auto& [t, d] : records) {
      auto it = delivered.find(t);
      if(it != delivered.end() && it->second == CLOSED) { unknowns -= d; r.unknowns_removed += d; ++r.reconciled; }
    }
  }
  if(solutions > 0) { r.answer = SAT; }
  else if(r.nodes >= node_limit) { r.answer = CUTOFF; }
  else if(unknowns > 0 || !exhaustive) { r.answer = UNKNOWN; }
  else { r.answer = UNSAT; }
  return r;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  if(argc > 1 && std::string(argv[1]) == worker_flag()) { return worker_main(); }
  const int instances = argc > 1 ? std::atoi(argv[1]) : 60;
  std::mt19937 gen(argc > 2 ? std::atoi(argv[2]) : 1);
  const char* names[] = {"unsat", "sat", "unknown", "node limit"};
  long failures = 0, unsound = 0, bad_points = 0, inconsistent = 0, cutoffs = 0, uass_mm = 0;
  long upgraded = 0, scip_sat = 0, pruned_total = 0, reconciled_total = 0, cancelled_total = 0, sent_total = 0;
  long leaf_upgraded = 0, leaf_sent = 0, leaf_bad = 0, leaf_pruned = 0, leaf_reconciled = 0;
  long answers_observe[4] = {0, 0, 0, 0}, answers_race[4] = {0, 0, 0, 0};
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 1 + (int)(gen() % 3);
    Net net = make_net(gen, n0, 3 + (int)(gen() % 4), 2 + (int)(gen() % 2), false, 2);
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.05, 0.4), u01(0, 1);
    std::vector<double> lo(n0), hi(n0);
    NStore root(AType{0}, net.num_neurons);
    double max_width = 0;
    for(int i = 0; i < n0; ++i) {
      const double c = uc(gen), w = uw(gen);
      lo[i] = (float)(c - w); hi[i] = (float)(c + w);
      max_width = std::max(max_width, hi[i] - lo[i]);
      root.embed(i, local_itv(LB2((float)lo[i]), UB2((float)hi[i])));
    }
    Strategy S{VO::ANTI_FIRST_FAIL, LO::SPLIT, 0};
    S.epsilon = (float)(max_width * (0.05 + 0.1 * u01(gen)));
    std::vector<std::vector<double>> samples, xs;
    for(int s = 0; s < 3000; ++s) {
      std::vector<double> x(n0);
      for(int i = 0; i < n0; ++i) { x[i] = lo[i] + (hi[i] - lo[i]) * u01(gen); }
      samples.push_back(eval(net, x));
      xs.push_back(x);
    }
    const LayerInfo& O = net.layers[net.output_layer];
    const int y0 = O.base;
    std::vector<double> ys;
    for(auto& v : samples) { ys.push_back(v[y0]); }
    std::sort(ys.begin(), ys.end());
    /** Thresholds near the minimum: many unknown leaves (the epsilon-boxes near the boundary). */
    const double q = (t % 3 == 0) ? -1e-3 : (t % 3 == 1 ? -1e-5 : 0.002);
    const float c0 = q < 0 ? (float)(ys.front() + q * (ys.back() - ys.front())) : (float)ys[(size_t)(q * (ys.size() - 1))];
    root.embed(y0, local_itv(LB2::top(), UB2(c0)));
    Prop prop;
    Region region;
    region.lb.assign(net.num_neurons, -std::numeric_limits<double>::infinity());
    region.ub.assign(net.num_neurons, std::numeric_limits<double>::infinity());
    for(int k = 0; k < n0; ++k) { region.lb[k] = (float)lo[k]; region.ub[k] = (float)hi[k]; }
    region.ub[y0] = c0;
    region.olb = region.lb; region.oub = region.ub;
    bool has_solution = false;
    for(auto& v : samples) { has_solution = has_solution || v[y0] <= (double)c0; }
    Propagator propagate(net, prop, t % 4 == 0, false);
    const int max_unstable = (t % 2 == 0) ? 20 : 2;
    for(int power : {0, 2}) {
      RaceOptions obs; obs.race = false; obs.delay = 0; obs.max_unstable = max_unstable;
      auto strict = [&](const std::vector<double>& x) { return eval(net, x)[y0] <= (double)c0; };
      const RaceResult o = race_replay(net, propagate, root, S, power, 200000, region, obs, strict);
      std::fesetround(FE_TONEAREST);
      ++answers_observe[o.answer];
      for(long delay : {0L, 3L, 1L << 30}) {
        RaceOptions ro; ro.race = true; ro.delay = delay; ro.max_unstable = max_unstable;
        const RaceResult k = race_replay(net, propagate, root, S, power, 200000, region, ro, strict);
        std::fesetround(FE_TONEAREST);
        if(delay == 0) { ++answers_race[k.answer]; pruned_total += k.pruned; sent_total += k.sent; }
        if(delay == (1L << 30)) { reconciled_total += k.reconciled; }
        cancelled_total += k.cancelled;
        uass_mm += k.uass_mismatches;
        cutoffs += k.answer == CUTOFF;
        if(k.answer == UNSAT && has_solution) {
          if(unsound < 5) {
            printf("  UNSOUND: instance %d, -sub %d, delay %ld (observe %s): pruned %ld, reconciled %ld, removed %ld\n", t, power, delay, names[o.answer], k.pruned, k.reconciled, k.unknowns_removed);
            for(size_t si = 0; si < samples.size(); ++si) {
              if(samples[si][y0] > (double)c0) { continue; }
              for(const auto& box : k.closed_boxes) {
                bool in = true;
                for(int q2 = 0; q2 < n0; ++q2) { in = in && xs[si][q2] >= box[2*q2] && xs[si][q2] <= box[2*q2+1]; }
                if(in) { printf("    a sampled solution (y0 - c0 = %.3g) is in a CLOSED node\n", samples[si][y0] - (double)c0); si = samples.size(); break; }
              }
            }
          }
          ++unsound;
        }
        if(k.answer == SAT && (k.point.empty() || eval(net, k.point)[y0] > (double)c0)) { ++bad_points; }
        const bool same = k.answer == o.answer;
        const bool up = o.answer == UNKNOWN && (k.answer == UNSAT || k.answer == SAT);
        const bool scip_found = k.answer == SAT && k.found_by_scip && o.answer != UNSAT;
        if(!(same || up || scip_found)) {
          if(inconsistent < 5) {
            printf("  INCONSISTENT: instance %d, -sub %d, delay %ld: race %s, observe %s (observe by SCIP: %d)\n", t, power, delay, names[k.answer], names[o.answer], (int)o.found_by_scip);
            if(!o.point.empty()) {
              const auto v = eval(net, o.point);
              printf("    observe point: y0 - c0 = %.3g (double), x =", v[y0] - (double)c0);
              for(double x : o.point) { printf(" %.9g", x); }
              printf("\n");
              for(const auto& box : k.closed_boxes) {
                bool in = true;
                for(int q2 = 0; q2 < n0; ++q2) { in = in && o.point[q2] >= box[2*q2] && o.point[q2] <= box[2*q2+1]; }
                if(in) { printf("    the point is in a CLOSED node:"); for(float f : box) { printf(" %.9g", (double)f); } printf("\n"); }
              }
            }
          }
          ++inconsistent;
        }
        upgraded += (o.answer == UNKNOWN && k.answer == UNSAT);
        if(getenv("RACE_DEBUG") && o.answer == UNKNOWN) {
          printf("  debug: instance %d -sub %d delay %ld: race %s, sent %ld, pruned %ld, recorded %ld, reconciled %ld, cancelled %ld, has_solution %d\n",
            t, power, delay, names[k.answer], k.sent, k.pruned, k.recorded, k.reconciled, k.cancelled, (int)has_solution);
        }
        scip_sat += k.found_by_scip;
      }
      /** `-scip_at leaf`. */
      for(long delay : {0L, 1L << 30}) {
        RaceOptions lo2; lo2.race = true; lo2.delay = delay; lo2.max_unstable = max_unstable; lo2.leaf = true;
        const RaceResult k = race_replay(net, propagate, root, S, power, 200000, region, lo2, strict);
        std::fesetround(FE_TONEAREST);
        leaf_sent += k.sent;
        leaf_bad += k.leaf_bad;
        uass_mm += k.uass_mismatches;
        cutoffs += k.answer == CUTOFF;
        if(delay == 0) { leaf_pruned += k.pruned; } else { leaf_reconciled += k.reconciled; }
        if(k.answer == UNSAT && has_solution) {
          if(unsound < 5) { printf("  UNSOUND (leaf): instance %d, -sub %d, delay %ld (observe %s)\n", t, power, delay, names[o.answer]); }
          ++unsound;
        }
        if(k.answer == SAT && (k.point.empty() || eval(net, k.point)[y0] > (double)c0)) { ++bad_points; }
        const bool same = k.answer == o.answer;
        const bool up = o.answer == UNKNOWN && (k.answer == UNSAT || k.answer == SAT);
        const bool scip_found = k.answer == SAT && k.found_by_scip && o.answer != UNSAT;
        if(!(same || up || scip_found)) {
          if(inconsistent < 5) { printf("  INCONSISTENT (leaf): instance %d, -sub %d, delay %ld: leaf %s, observe %s\n", t, power, delay, names[k.answer], names[o.answer]); }
          ++inconsistent;
        }
        leaf_upgraded += (o.answer == UNKNOWN && k.answer == UNSAT);
        scip_sat += k.found_by_scip;
      }
    }
  }
  printf("%d instances x 2 numbers of subproblems: observe: sat %ld, unsat %ld, unknown %ld; race (delay 0): sat %ld, unsat %ld, unknown %ld\n",
    instances, answers_observe[SAT], answers_observe[UNSAT], answers_observe[UNKNOWN], answers_race[SAT], answers_race[UNSAT], answers_race[UNKNOWN]);
  printf("unknown -> unsat with race: %ld (all delays); sat found by SCIP: %ld; nodes sent (delay 0): %ld, subtrees pruned (delay 0): %ld; records reconciled (large delay): %ld; nodes cancelled: %ld\n",
    upgraded, scip_sat, sent_total, pruned_total, reconciled_total, cancelled_total);
  printf("unsound unsat: %ld, bad points: %ld, inconsistent answers: %ld, node limit: %ld, is_uass mismatches: %ld\n",
    unsound, bad_points, inconsistent, cutoffs, uass_mm);
  printf("-scip_at leaf: nodes sent %ld (not epsilon-boxes: %ld), subtrees pruned (delay 0) %ld, records reconciled (large delay) %ld, unknown -> unsat %ld\n",
    leaf_sent, leaf_bad, leaf_pruned, leaf_reconciled, leaf_upgraded);
  failures = unsound + bad_points + inconsistent + cutoffs + uass_mm + (pruned_total == 0) + (reconciled_total == 0) + (upgraded == 0)
    + leaf_bad + (leaf_sent == 0) + (leaf_upgraded == 0) + (leaf_reconciled == 0);
  printf("%s\n", failures == 0 ? "all checks passed" : "SOME CHECKS FAILED");
  return failures != 0;
}
