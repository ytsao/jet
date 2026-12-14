// Copyright 2026 Yi-Nung Tsao
//
// Host test of the leaf check of `node_fixpoint` (`-arch jet`). `propagate` takes a node that is not
// empty and whose inputs are all points for a solution. With `-jet_interval_prop forward_backward`
// (and with `-jet_sym_skip_final_interval`), the inputs can be narrowed to points after the last
// forward propagation of the network, which then was never evaluated on them: without the leaf
// check, the search returns a false `sat`. On `unsat_v10_c26` of sat_relu, the backward sweep fixes
// the inputs to 0 or 1 and the point x = 0 (Y_0 = 0) was taken for a counterexample.
//
// The search is the depth-first input split of the kernel (the widest input, the lower half first,
// two points when the interval has no float in between) with the leaf rule of `propagate`, and every
// claimed solution is evaluated in `double`. With the leaf check (as in the kernel), it checks that no
// mode claims a solution; without it, it reports the false solutions of the sweeps.
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O2 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/leaf_check_test.cpp -o leaf_check_test

#include "search_replay_common.hpp"
#include <functional>
#include <string>

/** The network of `unsat_v10_c26` (VNN-COMP 2025, sat_relu, NeuroCodeBench 2.0): 10 inputs in [0, 1],
 * a ReLU layer of 46 neurons and 2 outputs, with the property  Y_0 >= 1  and  Y_1 <= 0  (unsat).
 * `W0` is (46, 10) and `W1` is (2, 46), row-major as in the ONNX file. */
static const int H = 46;
static const float W0[] = {-1.0f, 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f, -1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, -1.0f, -1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, -1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f, -1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, -1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, -1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, -1.0f, 0.0f, -1.0f, -1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.0f};
static const float B0[] = {-1.0f, -3.0f, -3.0f, 0.0f, -1.0f, -3.0f, 1.0f, 0.0f, -3.0f, -1.0f, 0.0f, -1.0f, -1.0f, -2.0f, 0.0f, -3.0f, -2.0f, -1.0f, -2.0f, -2.0f, -2.0f, -1.0f, -2.0f, -1.0f, -1.0f, -2.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
static const float W1[] = {-1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f};
static const float B1[] = {1.0f, 0.0f};

static Net make_unsat_v10_c26() {
  Net net;
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_INPUT, 0, 10, -1, -1, 0, 0, 0});
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_AFFINE, 10, H, 0, -1, 0, 0, 1});
  net.layers.push_back(LayerInfo{jet::symbolic::KIND_AFFINE, 10 + H, 2, 1, -1, 10 * H, H, 0});
  /** Column-major: the weight of `(c, j)` is at `weight_base + c * size + j`. */
  for(int c = 0; c < 10; ++c) for(int j = 0; j < H; ++j) { net.weights.push_back(W0[j * 10 + c]); }
  for(int c = 0; c < H; ++c) for(int j = 0; j < 2; ++j) { net.weights.push_back(W1[j * H + c]); }
  for(int j = 0; j < H; ++j) { net.biases.push_back(B0[j]); }
  for(int j = 0; j < 2; ++j) { net.biases.push_back(B1[j]); }
  net.num_neurons = 10 + H + 2;
  net.output_layer = 2;
  return net;
}

struct Mode { const char* name; bool fb; bool sym; int rounds; bool skip_final; bool leaf_check; };
static const Mode modes[] = {
  {"fixpoint", false, false, 0, false, true},
  {"forward_backward", true, false, 0, false, true},
  {"forward_backward + symbolic", true, true, 0, false, true},
  {"forward_backward + symbolic R1, skip final", true, true, 1, true, true},
  {"fixpoint + symbolic R1, skip final", false, true, 1, true, true},
  {"forward_backward, no leaf check", true, false, 0, false, false},
  {"fixpoint + symbolic R1, skip final, no leaf check", false, true, 1, true, false}};

int main() {
  const Net net = make_unsat_v10_c26();
  const int n0 = net.num_inputs(), y0 = net.layers[2].base, y1 = y0 + 1;
  Prop prop;
  NStore root(AType{0}, net.num_neurons);
  for(int i = 0; i < n0; ++i) { root.embed(i, local_itv(LB2(0.0f), UB2(1.0f))); }
  root.embed(y0, local_itv(LB2(1.0f), UB2::top()));
  root.embed(y1, local_itv(LB2::top(), UB2(0.0f)));
  const long limit = 20000;
  long errors = 0;
  const char* names[] = {"unsat", "sat", "unknown", "cutoff"};
  printf("%-50s %8s %8s %10s\n", "mode", "answer", "nodes", "false sat");
  for(const Mode& m : modes) {
    Propagator p(net, prop, m.sym, false);
    p.interval_forward_backward = m.fb;
    p.max_rounds = m.rounds;
    p.skip_final_interval = m.skip_final;
    p.leaf_check = m.leaf_check;
    long nodes = 0;
    bool false_sat = false;
    std::function<int(const NStore&)> dfs = [&](const NStore& node) -> int {
      if(++nodes > limit) { return CUTOFF; }
      NStore st(node);
      p(st);
      std::fesetround(FE_TONEAREST);
      if(st.is_bot()) { return UNSAT; }
      int widest = -1;
      float wbest = 0;
      for(int i = 0; i < n0; ++i) {
        const float w = st[i].ub().value() - st[i].lb().value();
        if(w > wbest) { widest = i; wbest = w; }
      }
      if(widest == -1) {  // the leaf rule of `propagate`: a solution.
        std::vector<double> x(n0);
        for(int i = 0; i < n0; ++i) { x[i] = st[i].lb().value(); }
        const auto v = eval(net, x);
        false_sat = !(v[y0] >= 1.0 - 1e-5 && v[y1] <= 1e-5);
        return SAT;
      }
      const float lw = st[widest].lb().value(), hw = st[widest].ub().value(), mid = battery::midpoint(lw, hw);
      NStore a(st), b(st);
      if(mid <= lw || mid >= hw) {
        a.embed(widest, local_itv(LB2(lw), UB2(lw)));
        b.embed(widest, local_itv(LB2(hw), UB2(hw)));
      }
      else {
        a.embed(widest, local_itv(LB2(lw), UB2(mid)));
        b.embed(widest, local_itv(LB2(mid), UB2(hw)));
      }
      const int ra = dfs(a);
      if(ra == SAT || ra == CUTOFF) { return ra; }
      const int rb = dfs(b);
      if(rb == SAT || rb == CUTOFF) { return rb; }
      return (ra == UNKNOWN || rb == UNKNOWN) ? UNKNOWN : UNSAT;
    };
    const int ans = dfs(root);
    std::fesetround(FE_TONEAREST);
    printf("%-50s %8s %8ld %10s\n", m.name, names[ans], nodes, false_sat ? "yes" : "no");
    if(m.leaf_check && ans == SAT) { ++errors; }
  }
  printf("(the instance is unsat: with the leaf check, no mode may answer sat)\n");
  printf("errors: %ld\n", errors);
  return errors == 0 ? 0 : 1;
}
