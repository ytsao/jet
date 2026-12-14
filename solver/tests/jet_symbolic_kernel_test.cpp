// Copyright 2026 Yi-Nung Tsao
//
// Host test of the symbolic pass of r14 (`include/jet_symbolic.hpp`): the composition in work items of
// a target and `SLOT_TILE` slot pairs accumulated in registers, the rows shared by the layers that are
// no longer read (`plan_form_rows`), the scale of the inputs that is not stored (`ROW_VIRTUAL`) and the
// sources whose forms are constant (`flag`). It compares it with the pass of before r14
// (`tests/jet_symbolic_reference.hpp`), on one thread:
//   * without plan (one row per neuron, as the reference): every value of every form, and the store;
//   * with the plan of the network, in both layouts: the store, and the forms of the output layer;
// after each of several rounds (a pass, then the interval fixpoint), with and without the clipping
// with the hidden neurons, and with `forward_only`. Values are compared with `==` (and NaN equal to
// NaN): a zero may differ in sign, since adding `w * 0` is skipped, which changes no value.
// The random networks have a scale of the inputs (`cora_2024`), some a scale with a ReLU, a residual
// layer, zero weights, and biases that make some ReLUs inactive (constant forms).
// It also times one pass of both on a network of the size of the MNIST models of `cora_2024`
// (784 inputs, 7 hidden layers of 250 neurons, 10 outputs).
//
// Build (from the turbo root, with the lala dependencies next to it as for LOCAL_DEPS):
//   clang++ -std=c++20 -O2 -frounding-math -DCUDA_THREADS_PER_BLOCK=256 -Iinclude -Itests
//     -I../cuda-battery/include -I../lala-core/include -I../lala-interval/include -I../lala-power/include
//     tests/jet_symbolic_kernel_test.cpp -o jet_symbolic_kernel_test
//   ./jet_symbolic_kernel_test [instances=300] [seed=1] [time=1]

#include "search_replay_common.hpp"
#include "jet_symbolic_reference.hpp"
#include <chrono>
#include <cstring>

static bool same(float a, float b) { return a == b || (a != a && b != b); }

static Net make_test_net(std::mt19937& rng, int n0, int width, int depth, bool hidden_scale, bool residual,
  bool input_scale, int n_out, double zero_weights, double bias_shift)
{
  Net net;
  std::normal_distribution<double> nb(0.0, 0.3);
  std::uniform_real_distribution<double> u01(0, 1), us(0.2, 4.0);
  auto add_layer = [&](int kind, int size, int src0, int src1, bool relu) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      std::normal_distribution<double> nd(0.0, std::sqrt(2.0 / fin));
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back(u01(rng) < zero_weights ? 0.0f : (float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)(nb(rng) - (u01(rng) < 0.3 ? bias_shift : 0.0))); }
    }
    else if(kind == jet::symbolic::KIND_SCALE) {
      for(int j = 0; j < size; ++j) {
        const double s = u01(rng) < 0.1 ? 0.0 : us(rng) * (u01(rng) < 0.3 ? -1.0 : 1.0);
        net.weights.push_back((float)s);
        net.biases.push_back((float)nb(rng));
      }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  add_layer(jet::symbolic::KIND_INPUT, n0, -1, -1, false);
  int prev = 0;
  if(input_scale) { prev = add_layer(jet::symbolic::KIND_SCALE, n0, 0, -1, false); }
  prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, true);
  if(hidden_scale) { prev = add_layer(jet::symbolic::KIND_SCALE, width, prev, -1, true); }
  const int skip = prev;
  for(int d = 1; d < depth; ++d) {
    prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, true);
    if(residual && d == 1) { prev = add_layer(jet::symbolic::KIND_ADD, width, prev, skip, true); }
  }
  net.output_layer = add_layer(jet::symbolic::KIND_AFFINE, n_out, prev, -1, false);
  return net;
}

static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int main(int argc, char** argv) {
  const int instances = argc > 1 ? std::atoi(argv[1]) : 300;
  const unsigned seed = argc > 2 ? (unsigned)std::atoi(argv[2]) : 1u;
  const bool timing = argc > 3 ? std::atoi(argv[3]) != 0 : true;
  std::mt19937 gen(seed);
  long store_diff = 0, form_diff = 0, output_form_diff = 0, comparisons = 0, rows_saved = 0, rows_total = 0;
  long virtual_layers = 0, constant_rows = 0;
  SeqGroup g;
  for(int t = 0; t < instances; ++t) {
    std::fesetround(FE_TONEAREST);
    const int n0 = 2 + (int)(gen() % 6);
    Net net = make_test_net(gen, n0, 3 + (int)(gen() % 6), 2 + (int)(gen() % 3), t % 3 == 1, t % 4 == 2,
      t % 2 == 0, 2 + (int)(gen() % 2), (t % 5 == 0) ? 0.3 : 0.0, (t % 3 == 0) ? 2.0 : 0.5);
    std::vector<int> layer_row;
    const int rows = jet::symbolic::plan_form_rows(net.layers, net.num_layers(), net.output_layer, layer_row);
    rows_total += net.num_neurons - n0;
    rows_saved += net.num_neurons - n0 - rows;
    for(int l = 1; l < net.num_layers(); ++l) { virtual_layers += layer_row[l] == jet::symbolic::ROW_VIRTUAL; }
    std::uniform_real_distribution<double> uc(-1, 1), uw(0.05, 0.6);
    NStore root(AType{0}, net.num_neurons);
    for(int i = 0; i < n0; ++i) {
      const double c = uc(gen), w = uw(gen);
      root.embed(i, local_itv(LB2((float)(c - w)), UB2((float)(c + w))));
    }
    const LayerInfo& O = net.layers[net.output_layer];
    Prop prop;
    if(t % 2 == 1) { prop.leqs.push_back(NeuronLeq{O.base, O.base + 1, (float)uc(gen)}); }
    root.embed(O.base, local_itv(LB2::top(), UB2((float)(uc(gen) * 2))));
    for(int mode = 0; mode < 3; ++mode) {
      const bool clip_hidden = mode == 1, forward_only = mode == 2;
      /** The reference, the pass without plan (both layouts), and with the plan (both layouts). */
      NStore s_ref(root), s_np(root), s_slot(root), s_neuron(root);
      for(NStore* s : {&s_ref, &s_np, &s_slot, &s_neuron}) { interval_fixpoint(net, prop, *s, forward_only); }
      std::vector<bound_type> f_ref(jet::symbolic_reference::storage_size(net.num_neurons, n0));
      std::vector<bound_type> f_np(jet::symbolic::storage_size(net.num_neurons, n0));
      std::vector<bound_type> f_slot(jet::symbolic::storage_size_rows(rows, n0));
      std::vector<bound_type> f_neuron(jet::symbolic::storage_size_rows(rows, n0));
      for(int round = 0; round < 4; ++round) {
        bool b_ref = s_ref.is_bot();
        if(b_ref) { break; }
        { NeuronsAccess a{s_ref}; jet::symbolic_reference::pass<bound_type>(g, net, prop, a, f_ref.data(), jet::symbolic::LAYOUT_SLOT, clip_hidden, forward_only); }
        { NeuronsAccess a{s_np}; jet::symbolic::pass<bound_type>(g, net, prop, a, f_np.data(), jet::symbolic::LAYOUT_SLOT, clip_hidden, forward_only); }
        { NeuronsAccess a{s_slot}; jet::symbolic::pass<bound_type>(g, net, prop, a, f_slot.data(), jet::symbolic::LAYOUT_SLOT, clip_hidden, forward_only, layer_row.data(), rows); }
        { NeuronsAccess a{s_neuron}; jet::symbolic::pass<bound_type>(g, net, prop, a, f_neuron.data(), jet::symbolic::LAYOUT_NEURON, clip_hidden, forward_only, layer_row.data(), rows); }
        std::fesetround(FE_TONEAREST);
        ++comparisons;
        /** The stores. */
        for(const NStore* s : {&s_np, &s_slot, &s_neuron}) {
          bool diff = s->is_bot() != s_ref.is_bot();
          for(int i = 0; !diff && !s_ref.is_bot() && i < net.num_neurons; ++i) {
            diff = !same((*s)[i].lb().value(), s_ref[i].lb().value()) || !same((*s)[i].ub().value(), s_ref[i].ub().value());
          }
          if(diff) {
            if(store_diff < 5) { printf("  STORE DIFFERS: instance %d mode %d round %d\n", t, mode, round); }
            ++store_diff;
          }
        }
        if(s_ref.is_bot()) { break; }
        /** Every form without plan (same layout and rows as the reference, plus the flags). */
        const size_t nf = jet::symbolic_reference::storage_size(net.num_neurons, n0);
        for(size_t k = 0; k < nf; ++k) {
          if(!same(f_np[k], f_ref[k])) {
            if(form_diff < 5) { printf("  FORM DIFFERS: instance %d mode %d round %d, value %zu: %a vs %a\n", t, mode, round, k, f_np[k], f_ref[k]); }
            ++form_diff;
            break;
          }
        }
        /** The forms of the output layer with the plan. */
        jet::symbolic_reference::SlotMajor<bound_type> ref{f_ref.data(), n0, (size_t)(net.num_neurons - n0)};
        jet::symbolic::SlotMajor<bound_type> slot{f_slot.data(), n0, (size_t)rows};
        jet::symbolic::NeuronMajor<bound_type> neuron{f_neuron.data(), n0, (size_t)rows};
        for(int j = 0; j < O.size; ++j) {
          const int r = layer_row[net.output_layer] + j;
          for(int sl = 0; sl < jet::symbolic::form_size(n0); ++sl) {
            const float a = ref.lower(O.base + j)[sl], b = ref.upper(O.base + j)[sl];
            if(!same(slot.lower(r)[sl], a) || !same(slot.upper(r)[sl], b) || !same(neuron.lower(r)[sl], a) || !same(neuron.upper(r)[sl], b)) {
              if(output_form_diff < 5) { printf("  OUTPUT FORM DIFFERS: instance %d mode %d round %d\n", t, mode, round); }
              ++output_form_diff;
              j = O.size;
              break;
            }
          }
        }
        for(int r = 0; r < rows; ++r) { constant_rows += slot.flag(r) != 0; }
        interval_fixpoint(net, prop, s_ref, forward_only);
        interval_fixpoint(net, prop, s_np, forward_only);
        interval_fixpoint(net, prop, s_slot, forward_only);
        interval_fixpoint(net, prop, s_neuron, forward_only);
      }
    }
  }
  std::fesetround(FE_TONEAREST);
  printf("instances: %d, rounds compared: %ld\n", instances, comparisons);
  printf("rows: %ld of %ld neurons not stored with the plan (%ld scales of the inputs not stored), constant rows seen: %ld\n",
    rows_saved, rows_total, virtual_layers, constant_rows);
  printf("stores differing: %ld, forms differing (no plan): %ld, output forms differing (plan): %ld\n", store_diff, form_diff, output_form_diff);

  if(timing) {
    /** One pass on a network of the size of the MNIST models of cora_2024, from the interval fixpoint. */
    std::mt19937 g2(7);
    Net big = make_test_net(g2, 784, 250, 7, false, false, false, 10, 0.0, 0.0);
    NStore st(AType{0}, big.num_neurons);
    std::uniform_real_distribution<double> u(0, 1);
    for(int i = 0; i < 784; ++i) { const double c = u(g2); st.embed(i, local_itv(LB2((float)std::max(0.0, c - 0.02)), UB2((float)std::min(1.0, c + 0.02)))); }
    Prop none;
    interval_fixpoint(big, none, st);
    std::vector<int> layer_row;
    const int rows = jet::symbolic::plan_form_rows(big.layers, big.num_layers(), big.output_layer, layer_row);
    std::vector<bound_type> f_ref(jet::symbolic_reference::storage_size(big.num_neurons, 784));
    std::vector<bound_type> f_new(jet::symbolic::storage_size_rows(rows, 784));
    NStore a(st), b(st);
    double t0 = now();
    { NeuronsAccess acc{a}; jet::symbolic_reference::pass<bound_type>(g, big, none, acc, f_ref.data(), jet::symbolic::LAYOUT_SLOT); }
    double t1 = now();
    { NeuronsAccess acc{b}; jet::symbolic::pass<bound_type>(g, big, none, acc, f_new.data(), jet::symbolic::LAYOUT_SLOT, false, false, layer_row.data(), rows); }
    double t2 = now();
    std::fesetround(FE_TONEAREST);
    bool equal = true;
    for(int i = 0; i < big.num_neurons; ++i) { equal = equal && same(a[i].lb().value(), b[i].lb().value()) && same(a[i].ub().value(), b[i].ub().value()); }
    printf("784-250x7-10, one pass on one CPU thread: reference %.2f s (%.1f MB of forms), r14 %.2f s (%.1f MB), same store: %s\n",
      t1 - t0, f_ref.size() * 4.0 / 1e6, t2 - t1, f_new.size() * 4.0 / 1e6, equal ? "yes" : "NO");
    if(!equal) { ++store_diff; }
  }
  return (store_diff != 0 || form_diff != 0 || output_form_diff != 0) ? 1 : 0;
}
