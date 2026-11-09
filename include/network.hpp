// Copyright 2026 Yi-Nung Tsao
#ifndef NETWORK_HPP
#define NETWORK_HPP

#include <cstdint>
#include <vector>
#include <string>

namespace jet {

    using tensor1d = std::vector<float>;
    using tensor2d = std::vector<tensor1d>;
    using tensor3d = std::vector<tensor2d>;
    using tensor4d = std::vector<tensor3d>;

enum class LayerType {
  Input,
  Sub,
  Div,
  Constant,
  MatMul,
  Add,
  Gemm,
  Conv,
  Flatten,
  Reshape,
  Dropout,
  Identity,
  Relu,
  Unknown
};

struct Layer {
  size_t size;
  size_t id;
  LayerType type;
  std::vector<std::string> neurons;
  std::vector<size_t> source_layers;

  // BatchNormalization
  float epsilon; 
  tensor1d scale; 
  tensor1d B;
  tensor1d input_mean;
  tensor1d input_var;

  // for leaky relu, in GNN, we will need this parameter.
  float alpha; 

  // for pads nodes 
  tensor1d pads; // this is also for Conv nodes.
  std::string pads_mode;
  float pads_value;

  tensor1d sub_values;
  tensor1d div_values;

  tensor1d biases;
  tensor2d weights;
  // For a MatMul node only (Gemm's A/B order is fixed by the ONNX spec):
  // whether the weight initializer was MatMul's first operand (W @ X,
  // weights shape [out][in], e.g. nnet2onnx-style exports) rather than its
  // second (X @ W, weights shape [in][out], e.g. the VNN-COMP acasxu-style
  // exports) — MatMul is a generic op with no fixed operand order, so
  // either the activation or the weight initializer can appear first.
  bool matmul_weight_first = false;
  tensor4d conv_weights;
  // Conv (see onnx_cnn.hpp): the kernel, flat in the ONNX layout [cout][cin / group][kh][kw] -- neither
  // nested (tensor4d) nor lowered to a matrix. `biases` then holds one value per output channel.
  tensor1d conv_kernel;
  // The shape of the output of the layer, batch first as in ONNX ([1, C, H, W], [1, N], ...).
  std::vector<int64_t> shape;
  // Flatten/Reshape/Dropout/Identity that is not the output of the graph: the layer has no variables of
  // its own, `neurons` are those of its source and no constraint is generated for it.
  bool passthrough = false;

  size_t batch_size;
  size_t input_dim;
  size_t output_dim;

  size_t input_height;
  size_t input_width;

  tensor1d kernel_shape;

  size_t input_channels;
  size_t output_channels;

  size_t conv_input_height;
  size_t conv_input_width;
  size_t conv_output_height;
  size_t conv_output_width;

  tensor1d dilations;
  size_t group;
  tensor1d strides;
  bool transA;
  bool transB = false;
};

} // namespace jet
#endif