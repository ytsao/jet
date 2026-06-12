// Copyright 2026 Yi-Nung Tsao
#ifndef NETWORK_HPP
#define NETWORK_HPP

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
  tensor4d conv_weights;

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