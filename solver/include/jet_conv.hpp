// Copyright 2026 Yi-Nung Tsao

#ifndef TURBO_JET_CONV_HPP
#define TURBO_JET_CONV_HPP

#include <cstdint>
#include <vector>
#include "battery/utility.hpp"

/** The 2D convolutions of `-arch jet` (`LAYER_CONV`, `symbolic::KIND_CONV`): a `Conv` of the ONNX graph
 * is kept as a convolution, its kernel in `weights` and its parameters in `convs` of the network, and every
 * propagator enumerates its terms from the kernel (`Row`, `Column`) instead of reading them from a lowered
 * matrix. Used by the parsing (`jet_parsing.hpp`), the propagators, `jet_scip.hpp` and the host tests.
 *
 * A 2D convolution of an input `[Cin, H, W]` (the layout NCHW of ONNX, without the batch) into an output
 * `[Cout, Ho, Wo]` is linear: the output neuron `(o, y, x)` (index `(o * Ho + y) * Wo + x`, the order of a
 * `Flatten` of the output) is \f$ b_o + \sum w_{o,i,u,v} \cdot in_{g \cdot Cin_g + i,\ y s_h - p_t + u d_h,\ x s_w - p_l + v d_w} \f$
 * over the input channels `i` of its group `g` and the kernel positions `(u, v)` that fall inside the
 * input (the padding is zero).
 *
 * The terms of a row (the inputs of one output neuron, `Row`) are enumerated over `(i, u, v)` in this
 * order, so their sources increase (channel, then line, then column): a sum over a row adds the same
 * terms in the same order as the dense layer with the same weights. The terms of a column (the outputs
 * that read one input neuron, `Column`) are enumerated so that their targets increase. A term outside the
 * input (in the padding) has the weight 0, and its neuron is a neuron of the input clamped into it, so that
 * it can always be read; every propagator skips the terms of weight 0, as for a dense layer (a zero weight
 * of the kernel is skipped the same way).
 *
 * Soundness. The terms are the same as those of the dense layer with the same weights, in the same order,
 * and every product and sum is rounded outward by the propagators (`battery::mul_down`, `add_down`, ...):
 * nothing here computes a value.
 */
namespace jet {
namespace conv {

/** The parameters of a 2D convolution (the attributes of the ONNX `Conv`, `auto_pad` resolved), and the
 * size `[ho, wo]` of its output (set by `output_shape`). Plain data, copied to the device. */
struct Conv2d {
  int cin = 1, h = 1, w = 1;    /**< the input `[cin, h, w]`. */
  int cout = 1, kh = 1, kw = 1; /**< the kernel `[cout, cin / group, kh, kw]`. */
  int sh = 1, sw = 1;           /**< `strides`. */
  int pt = 0, pl = 0, pb = 0, pr = 0;  /**< `pads` `[top, left, bottom, right]`. */
  int dh = 1, dw = 1;           /**< `dilations`. */
  int group = 1;
  int ho = 0, wo = 0;           /**< the output `[cout, ho, wo]`. */
};

/** The output size `[ho, wo]` of the convolution; false if the parameters are invalid or the output
 * is empty. */
inline bool output_shape(const Conv2d& c, int& ho, int& wo) {
  if(c.cin <= 0 || c.h <= 0 || c.w <= 0 || c.cout <= 0 || c.kh <= 0 || c.kw <= 0 || c.sh <= 0 || c.sw <= 0
    || c.dh <= 0 || c.dw <= 0 || c.group <= 0 || c.pt < 0 || c.pl < 0 || c.pb < 0 || c.pr < 0
    || c.cin % c.group != 0 || c.cout % c.group != 0)
  {
    return false;
  }
  const int64_t eh = static_cast<int64_t>(c.dh) * (c.kh - 1) + 1;
  const int64_t ew = static_cast<int64_t>(c.dw) * (c.kw - 1) + 1;
  const int64_t nh = static_cast<int64_t>(c.h) + c.pt + c.pb - eh;
  const int64_t nw = static_cast<int64_t>(c.w) + c.pl + c.pr - ew;
  if(nh < 0 || nw < 0) { return false; }
  ho = static_cast<int>(nh / c.sh + 1);
  wo = static_cast<int>(nw / c.sw + 1);
  return true;
}

/** Sets `c.ho`, `c.wo` (`output_shape`); false if the parameters are invalid. */
inline bool finish(Conv2d& c) { return output_shape(c, c.ho, c.wo); }

/** The number of output neurons `cout * ho * wo`. */
CUDA INLINE int64_t num_outputs(const Conv2d& c) { return static_cast<int64_t>(c.cout) * c.ho * c.wo; }

/** The number of weights of the kernel `cout * (cin / group) * kh * kw`. */
CUDA INLINE int64_t kernel_size(const Conv2d& c) {
  return static_cast<int64_t>(c.cout) * (c.cin / c.group) * c.kh * c.kw;
}

/** The terms of the row of the output neuron `j`: `size()` terms `(i, u, v)`, in increasing order of their
 * sources (see the top of the file). `kernel` is the kernel of the layer in the ONNX layout
 * `[cout][cin / group][kh][kw]` (a pointer, or anything indexable from 0, e.g. the weights of the network
 * shifted by the `weight_base` of the layer: see `kernel_of`).
 *
 *     conv::Row<K> row(c, kernel, j);
 *     for(int e = 0; e < row.size(); ++e) { int src; float w = row.term(e, src); if(w != 0) { ... } }
 *
 * `src` is the index of the source within the input layer; a term in the padding has the weight 0. */
template <class Kernel>
struct Row {
  const Conv2d& c;
  Kernel kernel;
  int cin_g, khw;
  int y0, x0;      /**< the position of the kernel `(0, 0)` in the input. */
  int ci0;         /**< the first input channel of the group of the row. */
  int64_t kbase;   /**< the offset of the kernel of the output channel in `kernel`. */

  CUDA INLINE Row(const Conv2d& c, Kernel kernel, int j): c(c), kernel(kernel) {
    cin_g = c.cin / c.group;
    khw = c.kh * c.kw;
    const int hw = c.ho * c.wo;
    const int o = j / hw;
    const int rem = j - o * hw;
    const int y = rem / c.wo;
    const int x = rem - y * c.wo;
    y0 = y * c.sh - c.pt;
    x0 = x * c.sw - c.pl;
    ci0 = (o / (c.cout / c.group)) * cin_g;
    kbase = static_cast<int64_t>(o) * cin_g * khw;
  }

  CUDA INLINE int size() const { return cin_g * khw; }

  /** The weight of the term `e` and, in `src`, its source in the input layer. */
  CUDA INLINE float term(int e, int& src) const {
    const int i = e / khw;
    const int r = e - i * khw;
    const int u = r / c.kw;
    const int v = r - u * c.kw;
    const int iy = y0 + u * c.dh;
    const int ix = x0 + v * c.dw;
    const bool inside = iy >= 0 && iy < c.h && ix >= 0 && ix < c.w;
    const int cy = iy < 0 ? 0 : (iy >= c.h ? c.h - 1 : iy);
    const int cx = ix < 0 ? 0 : (ix >= c.w ? c.w - 1 : ix);
    src = ((ci0 + i) * c.h + cy) * c.w + cx;
    return inside ? static_cast<float>(kernel[kbase + e]) : 0.0f;
  }
};

/** The terms of the column of the input neuron `src` (the outputs that read it): `size()` terms
 * `(o, u, v)` over the output channels `o` of its group, in increasing order of their targets: for each
 * output channel, the kernel positions are visited backward (`u`, then `v`, decreasing), so that the
 * output position `y = (iy + pt - u dh) / sh` (and likewise `x`) increases. A term whose output position
 * does not exist (not a multiple of the stride, or outside the output) has the weight 0, and its target
 * is an output neuron of the same channel. */
template <class Kernel>
struct Column {
  const Conv2d& c;
  Kernel kernel;
  int cin_g, cout_g, khw;
  int i;           /**< the channel of the source within its group. */
  int ny, nx;      /**< `iy + pt` and `ix + pl`. */
  int o0;          /**< the first output channel of the group of the source. */

  CUDA INLINE Column(const Conv2d& c, Kernel kernel, int src): c(c), kernel(kernel) {
    cin_g = c.cin / c.group;
    cout_g = c.cout / c.group;
    khw = c.kh * c.kw;
    const int hw = c.h * c.w;
    const int ci = src / hw;
    const int rem = src - ci * hw;
    const int iy = rem / c.w;
    const int ix = rem - iy * c.w;
    const int g = ci / cin_g;
    i = ci - g * cin_g;
    ny = iy + c.pt;
    nx = ix + c.pl;
    o0 = g * cout_g;
  }

  CUDA INLINE int size() const { return cout_g * khw; }

  /** The weight of the term `t` and, in `target`, its target in the output layer. */
  CUDA INLINE float term(int t, int& target) const {
    const int oo = t / khw;
    const int r = t - oo * khw;
    const int u = c.kh - 1 - r / c.kw;
    const int v = c.kw - 1 - (r - (r / c.kw) * c.kw);
    const int o = o0 + oo;
    const int dy = ny - u * c.dh;
    const int dx = nx - v * c.dw;
    const int y = dy >= 0 ? dy / c.sh : -1;
    const int x = dx >= 0 ? dx / c.sw : -1;
    const bool inside = dy >= 0 && dx >= 0 && y * c.sh == dy && x * c.sw == dx && y < c.ho && x < c.wo;
    const int cy = y < 0 ? 0 : (y >= c.ho ? c.ho - 1 : y);
    const int cx = x < 0 ? 0 : (x >= c.wo ? c.wo - 1 : x);
    target = (o * c.ho + cy) * c.wo + cx;
    return inside ? static_cast<float>(kernel[((static_cast<int64_t>(o) * cin_g + i) * c.kh + u) * c.kw + v]) : 0.0f;
  }
};

/** The kernel of the convolution layer `L` of the network `net`: its weights from `L.weight_base`. */
template <class Weights>
struct KernelOf {
  const Weights* weights;
  int base;
  CUDA INLINE float operator[](int64_t k) const { return static_cast<float>((*weights)[base + static_cast<int>(k)]); }
};

template <class Net, class Layer>
CUDA INLINE KernelOf<decltype(Net::weights)> kernel_of(const Net& net, const Layer& L) {
  return KernelOf<decltype(Net::weights)>{&net.weights, L.weight_base};
}

/** The parameters of the convolution layer `L` of the network `net`. */
template <class Net, class Layer>
CUDA INLINE const Conv2d& params_of(const Net& net, const Layer& L) { return net.convs[L.conv]; }

template <class Net, class Layer>
CUDA INLINE Row<KernelOf<decltype(Net::weights)>> row_of(const Net& net, const Layer& L, int j) {
  return Row<KernelOf<decltype(Net::weights)>>(params_of(net, L), kernel_of(net, L), j);
}

template <class Net, class Layer>
CUDA INLINE Column<KernelOf<decltype(Net::weights)>> column_of(const Net& net, const Layer& L, int src) {
  return Column<KernelOf<decltype(Net::weights)>>(params_of(net, L), kernel_of(net, L), src);
}

/** The number of terms of the convolution inside the input (the multiply-adds of one evaluation of the
 * layer, zero weights of the kernel included), for the statistics. */
CUDA INLINE int64_t num_terms(const Conv2d& c) {
  const int cin_g = c.cin / c.group;
  int64_t inside = 0;
  for(int y = 0; y < c.ho; ++y) {
    for(int u = 0; u < c.kh; ++u) {
      const int iy = y * c.sh - c.pt + u * c.dh;
      if(iy < 0 || iy >= c.h) { continue; }
      for(int x = 0; x < c.wo; ++x) {
        for(int v = 0; v < c.kw; ++v) {
          const int ix = x * c.sw - c.pl + v * c.dw;
          if(ix >= 0 && ix < c.w) { ++inside; }
        }
      }
    }
  }
  return inside * c.cout * cin_g;
}

/** The shape of the output of an ONNX `Reshape` of an input of shape `in` (with its batch dimension
 * first) to the constant `target` (`0` copies the dimension of the input, `-1` is inferred). False if
 * the target is invalid or does not have as many elements as the input. */
inline bool reshape(const std::vector<int64_t>& in, const std::vector<int64_t>& target, std::vector<int64_t>& out) {
  int64_t total = 1;
  for(int64_t d : in) { total *= d; }
  out.clear();
  int infer = -1;
  int64_t known = 1;
  for(size_t k = 0; k < target.size(); ++k) {
    int64_t d = target[k];
    if(d == 0) {
      if(k >= in.size()) { return false; }
      d = in[k];
    }
    if(d == -1) {
      if(infer >= 0) { return false; }
      infer = static_cast<int>(k);
      out.push_back(1);
      continue;
    }
    if(d <= 0) { return false; }
    out.push_back(d);
    known *= d;
  }
  if(infer >= 0) {
    if(known == 0 || total % known != 0) { return false; }
    out[infer] = total / known;
    known *= out[infer];
  }
  return known == total;
}

} // namespace conv
} // namespace jet

#endif
