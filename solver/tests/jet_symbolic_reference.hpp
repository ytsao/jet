// Copyright 2026 Yi-Nung Tsao
//
// The symbolic pass of `include/jet_symbolic.hpp` as it was before r14 (one thread per neuron, the
// forms composed in place in the storage, every neuron stored), kept as the reference that
// `tests/jet_symbolic_kernel_test.cpp` compares the current pass with. It uses the helpers of
// `jet_symbolic.hpp` (`add_scaled`, `concretize_lb`, `clip_inputs`, ...), which are unchanged.

#ifndef TURBO_TESTS_JET_SYMBOLIC_REFERENCE_HPP
#define TURBO_TESTS_JET_SYMBOLIC_REFERENCE_HPP

#include "jet_symbolic.hpp"

namespace jet {
namespace symbolic_reference {

using namespace ::jet::symbolic;

/** The layouts of before r14: every non-input neuron `i` has the row `i - n0`. */
template <class T>
struct NeuronMajor {
  using form = ContiguousForm<T>;
  T* data;
  int n0;
  form lower(int i) const { return form{data + static_cast<size_t>(i - n0) * static_cast<size_t>(neuron_stride(n0))}; }
  form upper(int i) const { return form{data + static_cast<size_t>(i - n0) * static_cast<size_t>(neuron_stride(n0)) + form_size(n0)}; }
};

template <class T>
struct SlotMajor {
  using form = StridedForm<T>;
  T* data;
  int n0;
  size_t stride;
  form lower(int i) const { return form{data + static_cast<size_t>(i - n0), stride}; }
  form upper(int i) const { return form{data + static_cast<size_t>(form_size(n0)) * stride + static_cast<size_t>(i - n0), stride}; }
};

inline size_t storage_size(int num_neurons, int n0) {
  return static_cast<size_t>(num_neurons - n0) * static_cast<size_t>(neuron_stride(n0));
}

/** One symbolic pass followed by input clipping, executed cooperatively by the threads of `group`.
 * `forms` is a layout (`NeuronMajor` or `SlotMajor`) over `storage_size(...)` values.
 * `hidden_clipping`: also clip the inputs with the hidden neurons (`clip_hidden`).
 * `forward_only` (`-forward_only`): the forms only bound the neurons (steps 1-4); nothing is clipped,
 * neither the inputs nor with the hidden neurons (`hidden_clipping` is ignored), and the comparisons
 * `x - y <= k` of the property are only checked: the store fails if  min_x Low_x(x) - Up_y(x) > k
 * (`difference_lb`). The bounds of the output neurons against the store are checked by their meet.
 * \return `true` (in at least one thread) if the store changed. */
template <class T, class Layout, class Group, class Net, class Prop, class Access>
bool pass(Group& group, const Net& net, const Prop& prop, Access& neurons, const Layout& forms,
  bool hidden_clipping = false, bool forward_only = false)
{
  const int n0 = net.num_inputs();
  bool changed = false;
  if(forward_only) { hidden_clipping = false; }

  /** 1-4: forms, concretization, ReLU relaxation and meet, layer by layer. */
  for(int l = 1; l < net.num_layers(); ++l) {
    const auto& L = net.layers[l];
    for(int j = group.rank(); j < L.size; j += group.size()) {
      const int target = L.base + j;
      const auto lower = forms.lower(target);
      const auto upper = forms.upper(target);
      if(L.kind == KIND_ADD) {
        set_const(lower, n0, T{0}, T{0});
        set_const(upper, n0, T{0}, T{0});
        const int operands[2] = {net.layers[L.src0].base + j, net.layers[L.src1].base + j};
        for(int src : operands) {
          if(src < n0) {
            add_input(lower, n0, src, T{1});
            add_input(upper, n0, src, T{1});
          }
          else {
            add_scaled(lower, forms.lower(src), n0, T{1});
            add_scaled(upper, forms.upper(src), n0, T{1});
          }
        }
      }
      else if(L.kind == KIND_SCALE) {
        /** \f$ s \cdot src + t \f$: the forms of `src` scaled by `s`, the lower one becoming the upper
         * one when `s < 0`, as for a single term of an affine neuron. */
        const T shift = static_cast<T>(net.biases[L.bias_base + j]);
        set_const(lower, n0, shift, shift);
        set_const(upper, n0, shift, shift);
        const T s = static_cast<T>(net.weights[L.weight_base + j]);
        const int src = net.layers[L.src0].base + j;
        if(s != T{0}) {
          if(src < n0) {
            add_input(lower, n0, src, s);
            add_input(upper, n0, src, s);
          }
          else {
            add_scaled(lower, s > T{0} ? forms.lower(src) : forms.upper(src), n0, s);
            add_scaled(upper, s > T{0} ? forms.upper(src) : forms.lower(src), n0, s);
          }
        }
      }
      else {
        const T bias = static_cast<T>(net.biases[L.bias_base + j]);
        set_const(lower, n0, bias, bias);
        set_const(upper, n0, bias, bias);
        const auto& S = net.layers[L.src0];
        for(int c = 0; c < S.size; ++c) {
          /** Weights are column-major: the weight of `(c, j)` is at `weight_base + c * size + j`. */
          const T w = static_cast<T>(net.weights[L.weight_base + c * L.size + j]);
          if(w == T{0}) { continue; }
          const int src = S.base + c;
          if(src < n0) {
            add_input(lower, n0, src, w);
            add_input(upper, n0, src, w);
          }
          else {
            add_scaled(lower, w > T{0} ? forms.lower(src) : forms.upper(src), n0, w);
            add_scaled(upper, w > T{0} ? forms.upper(src) : forms.lower(src), n0, w);
          }
        }
      }
      const T form_lb = concretize_lb<T>(lower, n0, neurons);
      const T form_ub = concretize_ub<T>(upper, n0, neurons);
      if(L.has_relu == 0) {
        if(hidden_clipping && l != net.output_layer) {  // the output neurons are clipped after the loop.
          changed |= clip_hidden<T>(lower, upper, form_lb, form_ub, neurons.lb(target), neurons.ub(target),
            n0, neurons);
        }
        changed |= neurons.meet(target, form_lb, form_ub);
        continue;
      }
      /** Bounds of the pre-activation `p`: `p <= y` always, and `p = y` when `y > 0`. */
      T p_lb = form_lb;
      T p_ub = battery::min(form_ub, neurons.ub(target));
      if(neurons.lb(target) > T{0}) { p_lb = battery::max(p_lb, neurons.lb(target)); }
      if(p_lb > p_ub) {
        changed |= neurons.fail(target);
        set_const(lower, n0, T{0}, T{0});
        set_const(upper, n0, T{0}, T{0});
        continue;
      }
      /** The forms of `p`, before they become those of `y`. */
      if(hidden_clipping) {
        changed |= clip_hidden<T>(lower, upper, form_lb, form_ub, p_lb, p_ub, n0, neurons);
      }
      if(p_ub <= T{0}) {          // inactive: y = 0.
        set_const(lower, n0, T{0}, T{0});
        set_const(upper, n0, T{0}, T{0});
      }
      else if(p_lb >= T{0}) {     // active: y = p, the forms of p are those of y.
      }
      else {                      // unstable (a NaN bound would land here too, never in "active").
        if(is_finite(p_lb) && is_finite(p_ub)) {
          const T slope = battery::div_up<T>(p_ub, battery::sub_down<T>(p_ub, p_lb));  // >= p_ub / (p_ub - p_lb), > 0.
          chord(upper, n0, slope, p_lb);
        }
        else {                    // no chord through an infinite bound: y <= p_ub.
          set_const(upper, n0, T{0}, p_ub);
        }
        /** `y >= p` holds always; DeepPoly keeps it when `p_ub > -p_lb` (false on an infinite `p_lb`). */
        if(!(p_ub > -p_lb)) { set_const(lower, n0, T{0}, T{0}); }
      }
      changed |= neurons.meet(target, battery::max(p_lb, T{0}), battery::max(p_ub, T{0}));
    }
    group.sync();
  }

  /** `forward_only`: the comparisons of the property are checked, one per thread. */
  if(forward_only) {
    for(int q = group.rank(); q < prop.size(); q += group.size()) {
      const auto& leq = prop.leqs[q];
      if(leq.x < n0 || leq.y < n0) { continue; }  // comparisons on inputs are handled by the interval deduction.
      if(difference_lb<T>(forms.lower(leq.x), forms.upper(leq.y), n0, neurons) > static_cast<T>(leq.k)) {
        changed |= neurons.fail(leq.x);
      }
    }
    group.sync();
    return changed;
  }

  /** Input clipping with the bounded output neurons and the comparisons of the property, one
   * constraint per thread (`clip_inputs` walks the inputs). */
  const auto& out_layer = net.layers[net.output_layer];
  const int num_constraints = 2 * out_layer.size + prop.size();
  for(int q = group.rank(); q < num_constraints; q += group.size()) {
    if(q < out_layer.size) {                // Low_out(x) <= ub(out)
      const int out = out_layer.base + q;
      const auto lower = forms.lower(out);
      changed |= clip_inputs<T>([&](int k, T& coef_min, T& coef_max) {
          coef_min = lower[coef_min_slot(k)];
          coef_max = lower[coef_max_slot(n0, k)];
        },
        lower[const_min_slot(n0)], neurons.ub(out), n0, neurons);
    }
    else if(q < 2 * out_layer.size) {       // -Up_out(x) <= -lb(out)
      const int out = out_layer.base + q - out_layer.size;
      const auto upper = forms.upper(out);
      changed |= clip_inputs<T>([&](int k, T& coef_min, T& coef_max) {
          coef_min = -upper[coef_max_slot(n0, k)];
          coef_max = -upper[coef_min_slot(k)];
        },
        -upper[const_max_slot(n0)], -neurons.lb(out), n0, neurons);
    }
    else {                                  // Low_x(x) - Up_y(x) <= k
      const auto& leq = prop.leqs[q - 2 * out_layer.size];
      if(leq.x < n0 || leq.y < n0) { continue; }  // comparisons on inputs are handled by the interval deduction.
      const auto lower_x = forms.lower(leq.x);
      const auto upper_y = forms.upper(leq.y);
      changed |= clip_inputs<T>([&](int k, T& coef_min, T& coef_max) {
          coef_min = battery::sub_down<T>(lower_x[coef_min_slot(k)], upper_y[coef_max_slot(n0, k)]);
          coef_max = battery::sub_up<T>(lower_x[coef_max_slot(n0, k)], upper_y[coef_min_slot(k)]);
        },
        battery::sub_down<T>(lower_x[const_min_slot(n0)], upper_y[const_max_slot(n0)]), static_cast<T>(leq.k),
        n0, neurons);
    }
  }
  group.sync();
  return changed;
}

/** `pass` over the raw storage `data` (of `storage_size(net.num_neurons, net.num_inputs())`
 * values) with the layout `layout` (`LAYOUT_NEURON` or `LAYOUT_SLOT`). The layout is the same
 * for all the threads, so the branch does not diverge. */
template <class T, class Group, class Net, class Prop, class Access>
bool pass(Group& group, const Net& net, const Prop& prop, Access& neurons, T* data, int layout,
  bool hidden_clipping = false, bool forward_only = false)
{
  const int n0 = net.num_inputs();
  if(layout == LAYOUT_NEURON) {
    return pass<T>(group, net, prop, neurons, NeuronMajor<T>{data, n0}, hidden_clipping, forward_only);
  }
  return pass<T>(group, net, prop, neurons, SlotMajor<T>{data, n0, static_cast<size_t>(net.num_neurons - n0)},
    hidden_clipping, forward_only);
}

} // namespace symbolic_reference
} // namespace jet

#endif
