// Copyright 2026 Yi-Nung Tsao
#ifndef ONNX_CNN_HPP
#define ONNX_CNN_HPP

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "onnx-1.15.0/onnx.proto3.pb.h"

#include "network.hpp"

/** The solver-independent part of reading a convolutional network for the z3/scip/ibex backends.
 *
 * Only the *layer description* is shared here (shapes, the attributes of `Conv`, the pass-through ops);
 * every backend still builds its own model from it, through its own `make_conv_node`.
 *
 * Memory: a `Conv` is never lowered to a matrix. Its kernel is kept flat in `Layer::conv_kernel`
 * (`cout * cin/group * kh * kw` floats, the ONNX layout), its bias per output channel in `Layer::biases`,
 * and the terms of the output neuron `j` are enumerated on the fly by `for_each_term` — only the kernel
 * positions that fall inside the input (the padding is zero) and only the nonzero weights. A dense lowering
 * of e.g. the first `Conv` of `relusplitter/cifar_biasfield` (3x32x32 -> 16x32x32) would be 16384 x 3072
 * floats = 192 MiB; its kernel is 432 floats.
 *
 * `Flatten`, `Reshape`, `Dropout` (inference) and `Identity` do not change the values nor their order (ONNX is
 * row-major), so they get no variables of their own: the layer reuses the neurons of its source
 * (`Layer::passthrough`). Only when such a layer is the output of the graph does it get its own `Y_i`.
 */
namespace jet {
namespace cnn {

using TensorMap = std::unordered_map<std::string, const onnx::TensorProto*>;

inline int64_t numel(const std::vector<int64_t>& shape) {
  int64_t n = 1;
  for(int64_t d : shape) { n *= d; }
  return n;
}

/** The input of the graph: its first input that is not an initializer (an ONNX model with `ir_version` < 4
 * lists every initializer among the inputs too, e.g. all of `collins_rul_cnn_2022`, whose `graph.input(0)`
 * is the kernel of the first `Conv`). */
inline const onnx::ValueInfoProto* graph_input(const onnx::GraphProto& graph) {
  std::unordered_map<std::string, bool> inits;
  for(const auto& t : graph.initializer()) { inits[t.name()] = true; }
  for(const auto& in : graph.input()) {
    if(inits.find(in.name()) == inits.end()) { return &in; }
  }
  return nullptr;
}

/** The initializers and the `value` of the `Constant` nodes, by name (pointers into the model, no copy). */
inline void collect_tensors(const onnx::GraphProto& graph, TensorMap& tensors) {
  for(const auto& t : graph.initializer()) { tensors[t.name()] = &t; }
  for(const auto& node : graph.node()) {
    if(node.op_type() != "Constant" || node.output_size() == 0) { continue; }
    for(const auto& attr : node.attribute()) {
      if(attr.name() == "value" && attr.has_t()) { tensors[node.output(0)] = &attr.t(); }
    }
  }
}

/** The values of an integer tensor (INT64 or INT32, as `*_data` or `raw_data`). */
inline bool read_ints(const onnx::TensorProto& t, std::vector<int64_t>& out) {
  out.clear();
  if(t.data_type() == onnx::TensorProto::INT64) {
    if(t.int64_data_size() > 0) {
      out.assign(t.int64_data().begin(), t.int64_data().end());
    }
    else {
      const std::string& raw = t.raw_data();
      if(raw.size() % sizeof(int64_t) != 0) { return false; }
      out.resize(raw.size() / sizeof(int64_t));
      if(!raw.empty()) { std::memcpy(out.data(), raw.data(), raw.size()); }
    }
    return true;
  }
  if(t.data_type() == onnx::TensorProto::INT32) {
    if(t.int32_data_size() > 0) {
      out.assign(t.int32_data().begin(), t.int32_data().end());
    }
    else {
      const std::string& raw = t.raw_data();
      if(raw.size() % sizeof(int32_t) != 0) { return false; }
      std::vector<int32_t> v(raw.size() / sizeof(int32_t));
      if(!raw.empty()) { std::memcpy(v.data(), raw.data(), raw.size()); }
      out.assign(v.begin(), v.end());
    }
    return true;
  }
  return false;
}

/** The values of a FLOAT tensor. Any other type is refused: reading e.g. a DOUBLE kernel as float would
 * change the network. */
inline bool read_floats(const onnx::TensorProto& t, tensor1d& out) {
  out.clear();
  if(t.data_type() != onnx::TensorProto::FLOAT) { return false; }
  if(t.float_data_size() > 0) {
    out.assign(t.float_data().begin(), t.float_data().end());
    return true;
  }
  const std::string& raw = t.raw_data();
  if(raw.size() % sizeof(float) != 0) { return false; }
  out.resize(raw.size() / sizeof(float));
  if(!raw.empty()) { std::memcpy(out.data(), raw.data(), raw.size()); }
  return true;
}

/** The shape of the input of the graph, with the batch first; an unknown (symbolic) batch is 1. False if
 * another dimension is unknown. */
inline bool input_shape(const onnx::ValueInfoProto& input, std::vector<int64_t>& shape) {
  shape.clear();
  const auto& dims = input.type().tensor_type().shape().dim();
  for(int k = 0; k < dims.size(); ++k) {
    int64_t d = dims[k].has_dim_value() ? dims[k].dim_value() : 0;
    if(d <= 0) {
      if(k != 0) { shape.clear(); return false; }
      d = 1;
    }
    shape.push_back(d);
  }
  return !shape.empty();
}

inline bool is_passthrough(LayerType t) {
  return t == LayerType::Flatten || t == LayerType::Reshape || t == LayerType::Dropout || t == LayerType::Identity;
}

/** `true` for the op types this header handles itself (the generic initializer loop of the backends must not
 * see their inputs: a `Conv` kernel is 4-D, a `Reshape` target is an INT64 1-D tensor, not a bias). */
inline bool handled_here(LayerType t) {
  return t == LayerType::Conv || is_passthrough(t);
}

/** The shape of the output of an ONNX `Reshape` of an input of shape `in` (batch first) to the constant
 * `target` (`0` copies the dimension of the input, `-1` is inferred). False if the target is invalid or
 * does not have as many elements as the input. */
inline bool reshape(const std::vector<int64_t>& in, const std::vector<int64_t>& target, std::vector<int64_t>& out) {
  const int64_t total = numel(in);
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

/** Fills a pass-through layer (`Flatten`, `Reshape`, `Dropout`, `Identity`): its source, size and shape.
 * `src` is the layer of `node.input(0)`. */
inline bool parse_passthrough(const onnx::NodeProto& node, const TensorMap& tensors, const Layer& src, Layer& layer, std::string& err) {
  layer.source_layers.assign(1, src.id);
  layer.size = src.size;
  const std::vector<int64_t> in = src.shape.empty() ? std::vector<int64_t>{1, static_cast<int64_t>(src.size)} : src.shape;
  if(layer.type == LayerType::Flatten) {
    int64_t axis = 1;
    for(const auto& attr : node.attribute()) {
      if(attr.name() == "axis") { axis = attr.i(); }
    }
    if(axis < 0) { axis += static_cast<int64_t>(in.size()); }
    if(axis < 0 || axis > static_cast<int64_t>(in.size())) { err = "Flatten: invalid axis"; return false; }
    int64_t a = 1, b = 1;
    for(int64_t k = 0; k < static_cast<int64_t>(in.size()); ++k) { (k < axis ? a : b) *= in[k]; }
    layer.shape = {a, b};
  }
  else if(layer.type == LayerType::Reshape) {
    if(node.input_size() < 2) { err = "Reshape: no shape input"; return false; }
    auto it = tensors.find(node.input(1));
    std::vector<int64_t> target;
    if(it == tensors.end() || !read_ints(*it->second, target)) {
      err = "Reshape: the target shape '" + node.input(1) + "' is not a constant INT64/INT32 tensor";
      return false;
    }
    for(const auto& attr : node.attribute()) {
      if(attr.name() == "allowzero" && attr.i() != 0) {
        for(int64_t d : target) {
          if(d == 0) { err = "Reshape: allowzero with a 0 in the target shape"; return false; }
        }
      }
    }
    if(!reshape(in, target, layer.shape)) { err = "Reshape: the target shape does not match the input"; return false; }
  }
  else if(layer.type == LayerType::Dropout) {
    // Dropout is the identity at inference. Refuse a model that asks for the training behaviour (random mask):
    // `is_test = 0` (opset < 7) or a `training_mode` input (opset >= 12) that is not the constant false.
    for(const auto& attr : node.attribute()) {
      if(attr.name() == "is_test" && attr.i() == 0) { err = "Dropout: is_test = 0 (training mode)"; return false; }
    }
    if(node.input_size() >= 3 && !node.input(2).empty()) {
      auto it = tensors.find(node.input(2));
      std::vector<int64_t> mode;
      bool is_false = false;
      if(it != tensors.end() && it->second->data_type() == onnx::TensorProto::BOOL) {
        const auto& t = *it->second;
        if(t.int32_data_size() > 0) { is_false = t.int32_data(0) == 0; }
        else if(!t.raw_data().empty()) { is_false = t.raw_data()[0] == 0; }
      }
      if(!is_false) { err = "Dropout: training_mode is not the constant false"; return false; }
    }
    layer.shape = in;
  }
  else {
    layer.shape = in;
  }
  if(numel(layer.shape) != static_cast<int64_t>(layer.size)) {
    err = node.op_type() + ": shape and size disagree";
    return false;
  }
  return true;
}

/** Fills a `Conv` layer from its node, the tensors of the graph and its source layer: the flat kernel
 * (`conv_kernel`), the bias per output channel (`biases`, zero if absent), the geometry (`kernel_shape`,
 * `pads` as `[top, left, bottom, right]`, `strides`, `dilations`, `group`, `input_channels`,
 * `output_channels`, `conv_input_*`, `conv_output_*`), `size` and `shape`. A 1-D `Conv` (`[1, C, L]`) is
 * read as a 2-D one over `[1, C, L, 1]`. `auto_pad` is resolved. */
inline bool parse_conv(const onnx::NodeProto& node, const TensorMap& tensors, const Layer& src, Layer& layer, std::string& err) {
  if(node.input_size() < 2) { err = "Conv: no kernel"; return false; }
  auto wit = tensors.find(node.input(1));
  if(wit == tensors.end()) { err = "Conv: the kernel '" + node.input(1) + "' is not a constant"; return false; }
  const onnx::TensorProto& W = *wit->second;
  const int rank = W.dims_size();
  if(rank != 3 && rank != 4) { err = "Conv: only 1-D and 2-D convolutions are supported"; return false; }
  const std::vector<int64_t>& in = src.shape;
  if(static_cast<int>(in.size()) != rank || in[0] != 1) {
    err = "Conv: the input must have the shape [1, C, H, W] (or [1, C, L] for a 1-D Conv)";
    return false;
  }
  if(!read_floats(W, layer.conv_kernel)) { err = "Conv: the kernel is not a FLOAT tensor"; return false; }

  const int64_t cout = W.dims(0), cin_g = W.dims(1);
  const int64_t kh = W.dims(2), kw = (rank == 4) ? W.dims(3) : 1;
  const int64_t cin = in[1], h = in[2], w = (rank == 4) ? in[3] : 1;
  int64_t group = 1;
  std::vector<int64_t> pads, strides, dilations, kernel;
  std::string auto_pad = "NOTSET";
  for(const auto& attr : node.attribute()) {
    if(attr.name() == "group") { group = attr.i(); }
    else if(attr.name() == "pads") { pads.assign(attr.ints().begin(), attr.ints().end()); }
    else if(attr.name() == "strides") { strides.assign(attr.ints().begin(), attr.ints().end()); }
    else if(attr.name() == "dilations") { dilations.assign(attr.ints().begin(), attr.ints().end()); }
    else if(attr.name() == "kernel_shape") { kernel.assign(attr.ints().begin(), attr.ints().end()); }
    else if(attr.name() == "auto_pad") { auto_pad = attr.s(); }
  }
  const size_t sp = static_cast<size_t>(rank - 2);  // number of spatial dimensions
  if(strides.empty()) { strides.assign(sp, 1); }
  if(dilations.empty()) { dilations.assign(sp, 1); }
  if(strides.size() != sp || dilations.size() != sp) { err = "Conv: strides/dilations of the wrong rank"; return false; }
  if(!kernel.empty() && (kernel.size() != sp || kernel[0] != kh || (rank == 4 && kernel[1] != kw))) {
    err = "Conv: kernel_shape disagrees with the kernel";
    return false;
  }
  if(group <= 0 || cin % group != 0 || cout % group != 0 || cin / group != cin_g) {
    err = "Conv: the channels do not match the kernel and the group";
    return false;
  }
  if(static_cast<int64_t>(layer.conv_kernel.size()) != cout * cin_g * kh * kw) { err = "Conv: kernel size"; return false; }

  // [begin..., end...] in the ONNX order; resolved to 2-D [top, left, bottom, right] below.
  const int64_t sh = strides[0], sw = (rank == 4) ? strides[1] : 1;
  const int64_t dh = dilations[0], dw = (rank == 4) ? dilations[1] : 1;
  if(sh <= 0 || sw <= 0 || dh <= 0 || dw <= 0) { err = "Conv: strides/dilations must be positive"; return false; }
  int64_t pt = 0, pl = 0, pb = 0, pr = 0;
  if(auto_pad == "NOTSET") {
    if(!pads.empty()) {
      if(pads.size() != 2 * sp) { err = "Conv: pads of the wrong rank"; return false; }
      pt = pads[0];
      pb = pads[sp];
      if(rank == 4) { pl = pads[1]; pr = pads[3]; }
    }
  }
  else if(auto_pad == "VALID") { }
  else if(auto_pad == "SAME_UPPER" || auto_pad == "SAME_LOWER") {
    const bool upper = auto_pad == "SAME_UPPER";
    auto same = [upper](int64_t n, int64_t k, int64_t s, int64_t d, int64_t& b, int64_t& e) {
      const int64_t o = (n + s - 1) / s;
      const int64_t total = std::max<int64_t>(0, (o - 1) * s + (k - 1) * d + 1 - n);
      b = upper ? total / 2 : total - total / 2;
      e = total - b;
    };
    same(h, kh, sh, dh, pt, pb);
    same(w, kw, sw, dw, pl, pr);
  }
  else { err = "Conv: unknown auto_pad '" + auto_pad + "'"; return false; }
  if(pt < 0 || pl < 0 || pb < 0 || pr < 0) { err = "Conv: negative pads"; return false; }

  const int64_t eh = dh * (kh - 1) + 1, ew = dw * (kw - 1) + 1;
  if(h + pt + pb < eh || w + pl + pr < ew) { err = "Conv: the kernel is larger than the padded input"; return false; }
  const int64_t ho = (h + pt + pb - eh) / sh + 1;
  const int64_t wo = (w + pl + pr - ew) / sw + 1;

  layer.biases.assign(static_cast<size_t>(cout), 0.0f);
  if(node.input_size() >= 3 && !node.input(2).empty()) {
    auto bit = tensors.find(node.input(2));
    if(bit == tensors.end() || !read_floats(*bit->second, layer.biases) || static_cast<int64_t>(layer.biases.size()) != cout) {
      err = "Conv: the bias is not a constant FLOAT tensor of size Cout";
      return false;
    }
  }

  layer.source_layers.assign(1, src.id);
  layer.group = static_cast<size_t>(group);
  layer.input_channels = static_cast<size_t>(cin);
  layer.output_channels = static_cast<size_t>(cout);
  layer.conv_input_height = static_cast<size_t>(h);
  layer.conv_input_width = static_cast<size_t>(w);
  layer.conv_output_height = static_cast<size_t>(ho);
  layer.conv_output_width = static_cast<size_t>(wo);
  layer.kernel_shape = {static_cast<float>(kh), static_cast<float>(kw)};
  layer.strides = {static_cast<float>(sh), static_cast<float>(sw)};
  layer.dilations = {static_cast<float>(dh), static_cast<float>(dw)};
  layer.pads = {static_cast<float>(pt), static_cast<float>(pl), static_cast<float>(pb), static_cast<float>(pr)};
  layer.size = static_cast<size_t>(cout * ho * wo);
  layer.shape = (rank == 4) ? std::vector<int64_t>{1, cout, ho, wo} : std::vector<int64_t>{1, cout, ho};
  if(numel(src.shape) != static_cast<int64_t>(src.size)) { err = "Conv: the source shape and size disagree"; return false; }
  return true;
}

/** Calls `f(source_index, kernel_index)` for every term of the output neuron `j` of the `Conv` layer `L`
 * (`j = (o * Ho + y) * Wo + x`, the order of a `Flatten` of the output): its value is
 * `biases[o] + sum conv_kernel[kernel_index] * source[source_index]`. Positions in the zero padding and zero
 * weights are skipped. The terms come in increasing `source_index`. */
template <class F>
inline void for_each_term(const Layer& L, size_t j, F&& f) {
  const size_t ho = L.conv_output_height, wo = L.conv_output_width;
  const size_t h = L.conv_input_height, w = L.conv_input_width;
  const size_t kh = static_cast<size_t>(L.kernel_shape[0]), kw = static_cast<size_t>(L.kernel_shape[1]);
  const int64_t sh = static_cast<int64_t>(L.strides[0]), sw = static_cast<int64_t>(L.strides[1]);
  const int64_t dh = static_cast<int64_t>(L.dilations[0]), dw = static_cast<int64_t>(L.dilations[1]);
  const int64_t pt = static_cast<int64_t>(L.pads[0]), pl = static_cast<int64_t>(L.pads[1]);
  const size_t cin_g = L.input_channels / L.group;
  const size_t cout_g = L.output_channels / L.group;
  const size_t o = j / (ho * wo);
  const int64_t y = static_cast<int64_t>((j / wo) % ho);
  const int64_t x = static_cast<int64_t>(j % wo);
  const size_t g = o / cout_g;
  for(size_t i = 0; i < cin_g; ++i) {
    const size_t ci = g * cin_g + i;
    for(size_t u = 0; u < kh; ++u) {
      const int64_t iy = y * sh - pt + static_cast<int64_t>(u) * dh;
      if(iy < 0 || iy >= static_cast<int64_t>(h)) { continue; }
      for(size_t v = 0; v < kw; ++v) {
        const int64_t ix = x * sw - pl + static_cast<int64_t>(v) * dw;
        if(ix < 0 || ix >= static_cast<int64_t>(w)) { continue; }
        const size_t k = ((o * cin_g + i) * kh + u) * kw + v;
        if(L.conv_kernel[k] == 0.0f) { continue; }
        f((ci * h + static_cast<size_t>(iy)) * w + static_cast<size_t>(ix), k);
      }
    }
  }
}

/** The output channel of the neuron `j` of a `Conv` layer (the index of its bias). */
inline size_t channel_of(const Layer& L, size_t j) {
  return j / (L.conv_output_height * L.conv_output_width);
}

/** Sets the shape of a layer of the other (non-CNN) types once its size is known, and checks what the
 * dense code of the backends relies on. Elementwise layers keep the shape of their source; Gemm/MatMul
 * produce `[1, size]`. */
inline bool infer_shape(Layer& layer, const std::vector<Layer>& layers, std::string& err) {
  const Layer* src = layer.source_layers.empty() ? nullptr : &layers[layer.source_layers[0]];
  if(layer.type == LayerType::Gemm || layer.type == LayerType::MatMul) {
    layer.shape = {1, static_cast<int64_t>(layer.size)};
    if(layer.type == LayerType::Gemm && src != nullptr && layer.weights.size() != src->size) {
      err = "Gemm: the weights expect " + std::to_string(layer.weights.size()) + " inputs, the source has "
          + std::to_string(src->size);
      return false;
    }
    return true;
  }
  if(src != nullptr && src->size == layer.size && !src->shape.empty()) { layer.shape = src->shape; }
  else { layer.shape = {1, static_cast<int64_t>(layer.size)}; }
  return true;
}

/** Fills a layer of a type for which `handled_here` holds, from its node: finds its source (the layer
 * computing `node.input(0)`) and calls `parse_conv` or `parse_passthrough`. */
inline bool parse_layer(const onnx::NodeProto& node, const TensorMap& tensors,
                        const std::unordered_map<std::string, size_t>& layer_index, const std::vector<Layer>& layers,
                        Layer& layer, std::string& err)
{
  if(node.input_size() < 1) { err = node.op_type() + ": no input"; return false; }
  auto it = layer_index.find(node.input(0));
  if(it == layer_index.end() || it->second >= layers.size() || tensors.count(node.input(0)) != 0) {
    err = node.op_type() + ": its input '" + node.input(0) + "' is not computed by the network";
    return false;
  }
  const Layer& src = layers[it->second];
  if(layer.type == LayerType::Conv) { return parse_conv(node, tensors, src, layer, err); }
  return parse_passthrough(node, tensors, src, layer, err);
}

/** Frees the parameters kept in the layers once the backend has built its model from them (the model holds
 * its own copy of the coefficients). */
inline void release_parameters(std::vector<Layer>& layers) {
  for(Layer& l : layers) {
    tensor1d().swap(l.conv_kernel);
    tensor2d().swap(l.weights);
    tensor1d().swap(l.biases);
    tensor1d().swap(l.sub_values);
    tensor1d().swap(l.div_values);
  }
}

} // namespace cnn
} // namespace jet

#endif
