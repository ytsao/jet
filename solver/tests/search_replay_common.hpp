// Copyright 2026 Yi-Nung Tsao
//
// The host replays of the search of `-arch jet` (`tests/relu_split_test.cpp`,
// `tests/uass_search_test.cpp`): random networks with the layers of JET (`jet::LayerInfo`), their
// evaluation in `double`, and the propagation of a node as `propagate` of the kernel (the interval
// deduction of JET, `jet_affine_v2.hpp`, alternated with the symbolic pass, `jet_symbolic.hpp`, and the
// backward contractor, `jet_backward.hpp`).

#ifndef TURBO_TESTS_SEARCH_REPLAY_COMMON_HPP
#define TURBO_TESTS_SEARCH_REPLAY_COMMON_HPP

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "battery/allocator.hpp"
#include "battery/utility.hpp"
#include "lala/vstore.hpp"
#include "lala/interval.hpp"
#include "lala/finterval.hpp"
#include "lala/light_branch.hpp"
#include "config.hpp"
#include "jet_affine_v2.hpp"
#include "jet_conv.hpp"
#include "jet_symbolic.hpp"
#include "uass.hpp"
#include "relu_split.hpp"
#include "jet_candidates.hpp"
#include "jet_backward.hpp"

using namespace lala;
using FItv = Interval<FLB<float, battery::local_memory>>;
using NStore = VStore<FItv, battery::standard_allocator>;
using local_itv = typename FItv::local_type;
using bound_type = typename FItv::LB::value_type;
using LB2 = typename local_itv::LB;
using UB2 = typename local_itv::UB;

// Mirrors of jet::LayerInfo, FastNNReluNetwork and FastProperty (same field names).
struct LayerInfo { int kind, base, size, src0, src1, weight_base, bias_base, has_relu; int sigmoid = 0; int conv = 0; };
struct Net {
  int num_neurons = 0, output_layer = 0;
  std::vector<LayerInfo> layers;
  std::vector<float> weights, biases;
  /** The parameters of the convolutions (`KIND_CONV`), their kernels being in `weights` (`add_conv`). */
  std::vector<jet::conv::Conv2d> convs;
  int num_inputs() const { return layers[0].size; }
  int num_layers() const { return (int)layers.size(); }
};
/** Appends to `net` the convolution `c` (its `ho`, `wo` set by `conv::finish`) of the layer `src`, with the
 * kernel `kernel` (ONNX layout `[cout][cin / group][kh][kw]`) and one bias per output neuron; returns
 * the index of the layer. */
static int add_conv(Net& net, int src, const jet::conv::Conv2d& c, const std::vector<float>& kernel,
  const std::vector<float>& bias, bool relu)
{
  LayerInfo L{jet::symbolic::KIND_CONV, net.num_neurons, (int)jet::conv::num_outputs(c), src, -1,
    (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
  L.conv = (int)net.convs.size();
  net.convs.push_back(c);
  net.weights.insert(net.weights.end(), kernel.begin(), kernel.end());
  net.biases.insert(net.biases.end(), bias.begin(), bias.end());
  net.layers.push_back(L);
  net.num_neurons += L.size;
  return (int)net.layers.size() - 1;
}
struct NeuronLeq { int x, y; float k; };
struct Prop {
  std::vector<NeuronLeq> leqs;
  int size() const { return (int)leqs.size(); }
};
struct NeuronsAccess {  // same as FastNNRelu::NeuronsAccess
  NStore& s;
  bound_type lb(int i) const { return s[i].lb().value(); }
  bound_type ub(int i) const { return s[i].ub().value(); }
  bool meet(int i, bound_type l, bound_type u) { return s.embed(i, local_itv(LB2(l), UB2(u))); }
  bool fail(int i) { return s.embed(i, local_itv::bot()); }
};
struct SeqGroup {
  int rank() const { return 0; }
  int size() const { return 1; }
  void sync() const {}
};

static Net make_net(std::mt19937& rng, int n0, int width, int depth, bool residual, int n_out) {
  Net net;
  auto add_layer = [&](int kind, int size, int src0, int src1, bool relu) {
    LayerInfo L{kind, net.num_neurons, size, src0, src1, (int)net.weights.size(), (int)net.biases.size(), relu ? 1 : 0};
    if(kind == jet::symbolic::KIND_AFFINE) {
      const int fin = net.layers[src0].size;
      std::normal_distribution<double> nd(0.0, std::sqrt(2.0 / fin)), nb(0.0, 0.1);
      for(int k = 0; k < fin * size; ++k) { net.weights.push_back((float)nd(rng)); }
      for(int j = 0; j < size; ++j) { net.biases.push_back((float)nb(rng)); }
    }
    net.layers.push_back(L);
    net.num_neurons += size;
    return (int)net.layers.size() - 1;
  };
  add_layer(jet::symbolic::KIND_INPUT, n0, -1, -1, false);
  int prev = add_layer(jet::symbolic::KIND_AFFINE, width, 0, -1, true);
  int skip = prev;
  for(int d = 1; d < depth; ++d) {
    prev = add_layer(jet::symbolic::KIND_AFFINE, width, prev, -1, true);
    if(residual && d == 1) { prev = add_layer(jet::symbolic::KIND_ADD, width, prev, skip, true); }
  }
  net.output_layer = add_layer(jet::symbolic::KIND_AFFINE, n_out, prev, -1, false);
  return net;
}

/** The values of the neurons at the point `x` in `double` (and, with `pre`, the values before the activation). */
static std::vector<double> eval(const Net& net, const std::vector<double>& x, std::vector<double>* pre = nullptr) {
  std::vector<double> v(net.num_neurons, 0.0);
  if(pre != nullptr) { pre->assign(net.num_neurons, 0.0); }
  for(int i = 0; i < net.num_inputs(); ++i) { v[i] = x[i]; }
  for(int l = 1; l < net.num_layers(); ++l) {
    const LayerInfo& L = net.layers[l];
    for(int j = 0; j < L.size; ++j) {
      double s;
      if(L.kind == jet::symbolic::KIND_ADD) {
        s = v[net.layers[L.src0].base + j] + v[net.layers[L.src1].base + j];
      }
      else if(L.kind == jet::symbolic::KIND_SCALE) {
        s = (double)net.weights[L.weight_base + j] * v[net.layers[L.src0].base + j] + (double)net.biases[L.bias_base + j];
      }
      else if(L.kind == jet::symbolic::KIND_CONV) {
        const LayerInfo& S = net.layers[L.src0];
        s = net.biases[L.bias_base + j];
        const auto row = jet::conv::row_of(net, L, j);
        for(int e = 0; e < row.size(); ++e) {
          int c;
          const double w = row.term(e, c);
          if(w != 0.0) { s += w * v[S.base + c]; }
        }
      }
      else {
        const LayerInfo& S = net.layers[L.src0];
        s = net.biases[L.bias_base + j];
        for(int c = 0; c < S.size; ++c) { s += (double)net.weights[L.weight_base + c * L.size + j] * v[S.base + c]; }
      }
      if(pre != nullptr) { (*pre)[L.base + j] = s; }
      v[L.base + j] = L.has_relu ? std::max(s, 0.0) : (L.sigmoid ? 1.0 / (1.0 + std::exp(-s)) : s);
    }
  }
  return v;
}

// --------------------------------------------------------------- propagation (as JET) ------
static bool deduce_add(const Net& net, NStore& neurons, const LayerInfo& L, int target, int j,
  bool forward_only = false)
{
  using RItv = FInterval<bound_type>;
  const int a_idx = net.layers[L.src0].base + j;
  const int b_idx = net.layers[L.src1].base + j;
  RItv a(neurons[a_idx].lb().value(), neurons[a_idx].ub().value());
  RItv b(neurons[b_idx].lb().value(), neurons[b_idx].ub().value());
  RItv t(neurons[target].lb().value(), neurons[target].ub().value());
  bool has_changed = false;
  if(L.has_relu == 0 && L.sigmoid == 0) {
    tell::fadd(t, a, b);
    has_changed |= neurons.embed(target, local_itv(LB2(t.lb().load()), UB2(t.ub().load())));
  }
  else {
    RItv sum;
    sum.join_top();
    tell::fadd(sum, a, b);
    if(L.sigmoid != 0) { jet::sigmoid::tell<bound_type>(t, sum); }
    else {
      RItv zero(bound_type{0});
      tell::fmax(t, sum, zero);
    }
    tell::fadd(sum, a, b);
    has_changed |= neurons.embed(target, local_itv(LB2(t.lb().load()), UB2(t.ub().load())));
  }
  if(forward_only) { return has_changed; }  // `-forward_only`: the branches are not tightened.
  has_changed |= neurons.embed(a_idx, local_itv(LB2(a.lb().load()), UB2(a.ub().load())));
  has_changed |= neurons.embed(b_idx, local_itv(LB2(b.lb().load()), UB2(b.ub().load())));
  return has_changed;
}

/** Mirror of `FastNNRelu::deduce_scale` (`LAYER_SCALE`: `target = s * src0 + t`). */
static bool deduce_scale(const Net& net, NStore& neurons, const LayerInfo& L, int target, int j,
  bool forward_only = false)
{
  using RItv = FInterval<bound_type>;
  const int a_idx = net.layers[L.src0].base + j;
  RItv a(neurons[a_idx].lb().value(), neurons[a_idx].ub().value());
  RItv s(static_cast<bound_type>(net.weights[L.weight_base + j]));
  RItv t(static_cast<bound_type>(net.biases[L.bias_base + j]));
  RItv y(neurons[target].lb().value(), neurons[target].ub().value());
  RItv p;
  p.join_top();
  tell::fmul(p, a, s);
  if(L.has_relu == 0 && L.sigmoid == 0) {
    tell::fadd(y, p, t);
  }
  else {
    RItv v;
    v.join_top();
    tell::fadd(v, p, t);
    if(L.sigmoid != 0) { jet::sigmoid::tell<bound_type>(y, v); }
    else {
      RItv zero(bound_type{0});
      tell::fmax(y, v, zero);
    }
    tell::fadd(v, p, t);
  }
  bool has_changed = neurons.embed(target, local_itv(LB2(y.lb().load()), UB2(y.ub().load())));
  if(forward_only) { return has_changed; }
  tell::fmul(p, a, s);
  has_changed |= neurons.embed(a_idx, local_itv(LB2(a.lb().load()), UB2(a.ub().load())));
  return has_changed;
}

static bool deduce_leq(NStore& neurons, const NeuronLeq& c) {
  bool ch = neurons.embed(c.x, local_itv(LB2::top(), UB2(battery::add_up<bound_type>(neurons[c.y].ub().value(), c.k))));
  ch |= neurons.embed(c.y, local_itv(LB2(battery::sub_down<bound_type>(neurons[c.x].lb().value(), c.k)), UB2::top()));
  return ch;
}

/** The deduction of the neuron `j` of the layer `l` (`FastNNRelu::deduce_layer_neuron`). */
static bool deduce_layer_neuron(const Net& net, NStore& st, int l, int j, bool forward_only) {
  const LayerInfo& L = net.layers[l];
  const int t = L.base + j;
  if(L.kind == jet::symbolic::KIND_ADD) {
    return deduce_add(net, st, L, t, j, forward_only);
  }
  if(L.kind == jet::symbolic::KIND_SCALE) {
    return deduce_scale(net, st, L, t, j, forward_only);
  }
  NeuronsAccess access{st};
  if(L.kind == jet::symbolic::KIND_CONV) {  // as `FastNNRelu::deduce_neuron_v2`
    const auto row = jet::conv::row_of(net, L, j);
    const int sbase = net.layers[L.src0].base;
    return jet::affine_v2::deduce_indexed<bound_type>(access,
      [&](int e) { int c; return static_cast<bound_type>(row.term(e, c)); },
      [&](int e) { int c; row.term(e, c); return sbase + c; },
      row.size(), t, static_cast<bound_type>(net.biases[L.bias_base + j]), jet::activation_of(L), !forward_only);
  }
  return jet::affine_v2::deduce<bound_type>(access,
    [&](int c) { return static_cast<bound_type>(net.weights[L.weight_base + c * L.size + j]); },
    net.layers[L.src0].base, net.layers[L.src0].size, t,
    static_cast<bound_type>(net.biases[L.bias_base + j]), jet::activation_of(L), !forward_only);
}

/** `-jet_interval_prop forward_backward` (`run_forward_backward` of `node_fixpoint`): one forward sweep,
 * the comparisons of the property once, one backward sweep. */
/** The forward sweep and the comparisons of the property once (`run_forward_sweep`). */
static void forward_sweep(const Net& net, const Prop& prop, NStore& st) {
  for(int l = 1; l < net.num_layers() && !st.is_bot(); ++l) {
    for(int j = 0; j < net.layers[l].size; ++j) { deduce_layer_neuron(net, st, l, j, true); }
  }
  if(!st.is_bot()) {
    for(const NeuronLeq& c : prop.leqs) { deduce_leq(st, c); }
  }
}

static void interval_forward_backward(const Net& net, const Prop& prop, NStore& st) {
  forward_sweep(net, prop, st);
  for(int l = net.num_layers() - 1; l >= 1 && !st.is_bot(); --l) {
    for(int j = 0; j < net.layers[l].size; ++j) { deduce_layer_neuron(net, st, l, j, false); }
  }
}

/** The interval fixpoint of JET; `forward_only` as `-forward_only` (`FastNNRelu::forward_only`). */
static void interval_fixpoint(const Net& net, const Prop& prop, NStore& st, bool forward_only = false) {
  bool changed = true;
  int passes = 0;
  while(changed && !st.is_bot() && passes++ < 2000) {
    changed = false;
    for(int l = 1; l < net.num_layers(); ++l) {
      for(int j = 0; j < net.layers[l].size; ++j) {
        changed |= deduce_layer_neuron(net, st, l, j, forward_only);
      }
    }
    for(const NeuronLeq& c : prop.leqs) { changed |= deduce_leq(st, c); }
  }
}

/** `propagate` of the kernel: the interval fixpoint, alternated with the symbolic rounds
 * (`node_fixpoint`); `forward_only` as `-forward_only`. */
struct Propagator {
  const Net& net;
  const Prop& prop;
  bool sym;
  bool clip_hidden;
  bool forward_only;
  /** `-jet_interval_prop forward`: the interval deductions project forward only (implied by
   * `forward_only`), but the symbolic pass still clips. */
  bool interval_forward;
  /** `-jet_sym_rounds` (0: until a round changes nothing) and `-jet_sym_skip_final_interval`. */
  int max_rounds = 0;
  bool skip_final_interval = false;
  /** `-jet_interval_prop forward_backward`: the sweeps instead of the interval fixpoint. */
  bool interval_forward_backward = false;
  /** The leaf check of `node_fixpoint` (always on in the kernel; off only to show what it prevents). */
  bool leaf_check = true;
  /** The rows of the forms (`FastNNReluNetwork::form_row`, `symbolic::plan_form_rows`), and the
   * layout of the forms (`-jet_sym_layout`, default `slot`). */
  std::vector<int> layer_row;
  int rows = 0;
  int layout = jet::symbolic::LAYOUT_SLOT;
  std::vector<bound_type> forms;
  /** `-jet_backward` (`node_fixpoint` with `backward`): 0, none; 1, the rows of the property; 2, all the
   * rows; at most `bwd_rounds` passes (`-jet_bwd_rounds`), with the options `bwd` (`clip`, `et`, `rows`),
   * from the bounds of the pre-activations of the root `root_p` (`set_root`, empty: none). */
  int backward = 0;
  int bwd_rounds = 4;
  jet::backward::Options bwd;
  std::vector<bound_type> bwd_values;
  std::vector<int> bwd_ints;
  std::vector<bound_type> root_p;
  /** `relu_select_split` of the kernel: the bounds of the pre-activations of the last symbolic round
   * (`symbolic::pass`, `pre`; kept when `keep_pre`), and whether the last node ran a symbolic round
   * (`forms_current`) and the backward contractor (`bwd_current`). */
  bool keep_pre = false;
  std::vector<bound_type> sym_pre;
  bool forms_current = false;
  bool bwd_current = false;
  bound_type* pre_ptr() {
    if(!keep_pre) { return nullptr; }
    if(sym_pre.size() != size_t(2 * net.num_neurons)) { sym_pre.assign(2 * net.num_neurons, bound_type{0}); }
    return sym_pre.data();
  }
  jet::backward::Scratch<bound_type> scratch() {
    int wmax = 0;
    for(const auto& L : net.layers) { wmax = std::max(wmax, L.size); }
    const int R = jet::backward::rows_per_group(bwd.rows);
    if(bwd_values.empty()) {
      bwd_values.assign(jet::backward::scratch_values(net.num_neurons, R), bound_type{0});
      bwd_ints.assign(jet::backward::scratch_ints(net.num_layers(), wmax, R), 0);
    }
    return jet::backward::make_scratch<bound_type>(bwd_values.data(), bwd_ints.data(), net.num_neurons, net.num_layers(), wmax, R);
  }
  Propagator(const Net& net, const Prop& prop, bool sym, bool clip_hidden, bool forward_only = false,
    bool interval_forward = false)
   : net(net), prop(prop), sym(sym), clip_hidden(clip_hidden), forward_only(forward_only),
     interval_forward(forward_only || interval_forward)
  {
    rows = jet::symbolic::plan_form_rows(net.layers, net.num_layers(), net.output_layer, layer_row);
    forms.resize(jet::symbolic::storage_size_rows(rows, net.num_inputs()));
  }
  void interval(NStore& st) {
    if(interval_forward_backward && !interval_forward) { ::interval_forward_backward(net, prop, st); }
    else { interval_fixpoint(net, prop, st, interval_forward); }
  }
  /** One backward pass on `st` (`backward_round` of the kernel). */
  bool backward_pass(NStore& st, bool full, bool reuse) {
    SeqGroup g;
    NeuronsAccess access{st};
    jet::backward::Options o = bwd;
    o.neurons = full;
    o.spec = true;
    o.clip = bwd.clip && !forward_only;
    o.reuse = reuse;
    const auto s = scratch();
    const bool ch = jet::backward::pass<bound_type>(g, net, prop, access, s, root_p.empty() ? nullptr : root_p.data(), o);
    std::fesetround(FE_TONEAREST);
    return ch;
  }
  /** The root of the disjunct (`gpu_root_symbolic` with `-jet_backward`): its fixpoint with all the rows,
   * and the bounds of its pre-activations for the nodes. */
  void set_root(NStore& st) {
    root_p.clear();
    const int saved = backward;
    backward = 2;
    (*this)(st);
    backward = saved;
    const auto s = scratch();
    root_p.assign(2 * net.num_neurons, bound_type{0});
    for(int i = 0; i < net.num_neurons; ++i) {
      root_p[i] = st.is_bot() ? -INFINITY : s.p_lb[i];
      root_p[net.num_neurons + i] = st.is_bot() ? INFINITY : s.p_ub[i];
    }
    for(int l = 0; l < net.num_layers(); ++l) {
      if(jet::backward::has_activation(net.layers[l])) { continue; }
      for(int j = 0; j < net.layers[l].size; ++j) {
        root_p[net.layers[l].base + j] = -INFINITY;
        root_p[net.num_neurons + net.layers[l].base + j] = INFINITY;
      }
    }
  }
  void operator()(NStore& st) {
    forms_current = false;
    bwd_current = false;
    interval(st);
    bool unchecked_inputs = interval_forward_backward && !interval_forward;
    SeqGroup g;
    const int cap = max_rounds > 0 ? max_rounds : 1000;
    if(backward != 0) {
      /** `node_fixpoint` with `backward`. */
      int sym_rounds = 0, bwd_done = 0;
      while(!st.is_bot()) {
        const bool sym_now = sym && sym_rounds < cap;
        const bool bwd_now = bwd_done < bwd_rounds;
        if(!sym_now && !bwd_now) { break; }
        bool changed = false;
        if(sym_now) {
          ++sym_rounds;
          forms_current = true;
          NeuronsAccess access{st};
          changed = jet::symbolic::pass<bound_type>(g, net, prop, access, forms.data(), layout, clip_hidden, forward_only,
            layer_row.data(), rows, pre_ptr()) || changed;
        }
        if(bwd_now && !st.is_bot()) {
          ++bwd_done;
          bwd_current = true;
          changed = backward_pass(st, backward == 2, bwd_done > 1) || changed;
        }
        if(!changed) { break; }
        interval(st);
      }
      if(leaf_check && unchecked_inputs && !st.is_bot()) {
        bool points = true;
        for(int k = 0; k < net.num_inputs(); ++k) { points = points && st[k].lb().value() == st[k].ub().value(); }
        if(points) { forward_sweep(net, prop, st); }
      }
      return;
    }
    for(int r = 0; sym && !st.is_bot() && r < cap; ++r) {
      NeuronsAccess access{st};
      forms_current = true;
      if(!jet::symbolic::pass<bound_type>(g, net, prop, access, forms.data(), layout, clip_hidden, forward_only,
        layer_row.data(), rows, pre_ptr())) { break; }
      if(skip_final_interval && max_rounds > 0 && r == max_rounds - 1) {
        unchecked_inputs = unchecked_inputs || !forward_only;
        break;
      }
      interval(st);
    }
    /** The leaf check of `node_fixpoint`: inputs narrowed to points after the last forward propagation
     * are propagated forward once. */
    if(leaf_check && unchecked_inputs && !st.is_bot()) {
      bool points = true;
      for(int k = 0; k < net.num_inputs(); ++k) { points = points && st[k].lb().value() == st[k].ub().value(); }
      if(points) { forward_sweep(net, prop, st); }
    }
  }
};

/** Mirror of `check_candidates` of the kernel (`-jet_candidates`, `jet_candidates.hpp`), on one thread:
 * the candidates of the node `st` within the inner bounds `inner`, with the corners when `forms` (a
 * `Propagator` whose last pass was on this node) is given. On success, `true` is returned and the
 * inputs of the counterexample are in `x`. `st` is not changed. `tested` receives the number of points
 * tested. */
static bool check_candidates(const Net& net, const NStore& st, const NStore& inner, const Prop& cand_prop,
  const Propagator* forms, int& tested, std::vector<double>& x)
{
  struct Bounds {
    const NStore& s;
    bound_type lb(int i) const { return s[i].lb().value(); }
    bound_type ub(int i) const { return s[i].ub().value(); }
  };
  const int n0 = net.num_inputs();
  tested = 0;
  if(st.is_bot() || inner.is_bot()) { return false; }
  std::vector<bound_type> lo(n0), hi(n0);
  for(int k = 0; k < n0; ++k) {
    lo[k] = std::max(st[k].lb().value(), inner[k].lb().value());
    hi[k] = std::min(st[k].ub().value(), inner[k].ub().value());
    if(!(lo[k] <= hi[k]) || !jet::symbolic::is_finite(lo[k]) || !jet::symbolic::is_finite(hi[k])) { return false; }
  }
  const Bounds inner_bounds{inner};
  const int* form_row = forms ? forms->layer_row.data() : nullptr;
  auto coef = [&](int r, bool upper, int k) {
    return jet::candidates::coef_mid<bound_type>(forms->forms.data(), forms->layout, n0, forms->rows, r, upper, k);
  };
  const int num_ids = jet::candidates::num_candidates(cand_prop.size(), net.layers[net.output_layer].size);
  for(int id = 0; id < num_ids; ++id) {
    if(!jet::candidates::applicable<bound_type>(id, net, cand_prop, inner_bounds, form_row, forms != nullptr)) { continue; }
    ++tested;
    std::vector<double> plo(net.num_neurons, 0.0), phi(net.num_neurons, 0.0);
    for(int k = 0; k < n0; ++k) {
      const bound_type v = jet::candidates::value<bound_type>(id, k, lo[k], hi[k], net, cand_prop, form_row, coef);
      plo[k] = phi[k] = static_cast<double>(v);
    }
    SeqGroup g;
    jet::candidates::evaluate(g, net, plo.data(), phi.data());
    bool ok = true;
    for(int i = 0; ok && i < net.num_neurons; ++i) { ok = jet::candidates::neuron_ok(i, plo.data(), phi.data(), inner_bounds); }
    for(int q = 0; ok && q < cand_prop.size(); ++q) { ok = jet::candidates::leq_ok(cand_prop.leqs[q], plo.data(), phi.data()); }
    if(ok) {
      x.assign(plo.begin(), plo.begin() + n0);
      return true;
    }
  }
  return false;
}

enum Answer { UNSAT = 0, SAT = 1, UNKNOWN = 2, CUTOFF = 3 };

#endif
