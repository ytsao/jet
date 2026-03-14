// Copyright 2026 Yi-Nung Tsao
#ifndef PARSER_HPP
#define PARSER_HPP

#include <cassert>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <unordered_map>
#include <string>
#include <iostream>
#include <fstream>
#include <deque>

#include "onnx-1.15.0/onnx.proto3.pb.h"
#include <google/protobuf/message_lite.h>
#include <ibex_CtcCompo.h>
#include <ibex_CtcHC4.h>
#include <ibex_CtcUnion.h>
#include <ibex_NumConstraint.h>
#include "peglib.h"

#include "ccsp4nnv.hpp"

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
  MaxPool,           
  BatchNormalization, 
  Dropout,            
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

  tensor1d sub_values;
  tensor1d div_values;

  tensor1d biases;
  tensor2d weights;
  tensor4d conv_weights;

  size_t input_dim;
  size_t output_dim;

  size_t input_height;
  size_t input_width;

  size_t kernel_height;
  size_t kernel_width;

  size_t input_channels;
  size_t output_channels;

  size_t conv_input_height;
  size_t conv_input_width;
  size_t conv_output_height;
  size_t conv_output_width;

  size_t dilations;
  size_t group;
  size_t pads;
  size_t strides;
  bool transA;
  bool transB;
};

inline ibex::Interval string_to_real(const std::string& s) {
  #if !defined(__GNUC__) && !defined(_MSC_VER)
    #pragma STDC FENV_ACCESS ON
  #endif
  int old = std::fegetround();
  int r = std::fesetround(FE_DOWNWARD);
  assert(r == 0);
  double lb = std::strtod(s.c_str(), nullptr);
  r = std::fesetround(FE_UPWARD);
  assert(r == 0);
  double ub = std::strtod(s.c_str(), nullptr);
  std::fesetround(old);
  return ibex::Interval(lb, ub);
}

class Parser {
    using SV = peg::SemanticValues;

    jet::Model ibex_solver;
    std::vector<Layer> layers;
    std::vector<ibex::NumConstraint*> num_constraint_storage_;
    const std::string& vnnlib_directory;
    const std::string& onnx_model_directory;
    bool error;
public: 
    Parser(const std::string& vnnlib_directory, const std::string& onnx_model_directory): vnnlib_directory(vnnlib_directory), onnx_model_directory(onnx_model_directory), error(false) {}

    bool execute() {
      if (nparse()) {
        std::cout << "nparse success\n";
        if (pparse()) {
          std::cout << "pparse success\n";
          return true;
        }
        else {
          std::cerr << "Failed to parse vnnlib file." << std::endl;
          error = true;
          return false;
        }
      }
      else {
        std::cerr << "Failed to parse onnx model." << std::endl;
        error = true;
        return false;
      }
    }

    ibex::System& get_system() {
      return ibex_solver.get_system();
    }

    const ibex::System& get_system() const {
      return ibex_solver.get_system();
    }

    ibex::CtcCompo& get_statements() {
      return ibex_solver.get_statements();
    }

    const ibex::CtcCompo& get_statements() const {
      return ibex_solver.get_statements();
    }

private:
    bool pparse() {
      peg::parser parser(R"(
				Statements    <- (DeclareVar / Assertion / Comment)+

				Integer       <- < [+-]?[0-9]+ >
				Real          <- < ('inf' / '-inf' /
														[+-]?[0-9]+ (('.' (&'..' / !'.') [0-9]*) /
														([Ee][+-]?[0-9]+)) ) >
				Identifier    <- < [a-zA-Z_][a-zA-Z0-9_]* >

				BinaryOp      <- < '<=' / '>=' >
				LogicOp       <- < 'and' / 'or' >

				DeclareVar    <- '(' 'declare-const' Identifier 'Real' ')'
				Bound         <- '(' BinaryOp Identifier (Real / Integer / Identifier) ')'
				Constraint    <- '(' LogicOp Bound* ')'
				Assertion     <- '(' 'assert' Bound ')' / '(' 'assert' '(' LogicOp+ Constraint* '))'

				~Comment       <- ';' [^\n\r]* [ \n\r\t]*
				%whitespace   <- [ \n\r\t]*
			)");
      assert(static_cast<bool>(parser) == true);

      parser["Statements"] = [this](const SV& sv) { return make_statements(sv); };
      parser["Integer"] = [](const SV& sv) { return sv.token_to_number<double>(); };
      parser["Real"] = [](const SV& sv) { return sv.token_to_number<double>(); };
      parser["Identifier"] = [](const SV& sv) { return sv.token_to_string(); };
      parser["BinaryOp"] = [](const SV& sv) { return sv.token_to_string(); };
      parser["LogicOp"] = [](const SV& sv) { return sv.token_to_string(); };
      parser["DeclareVar"] = [this](const SV& sv) { return make_variable_decl(sv); };
      parser["Bound"] = [this](const SV& sv) { return make_bound(sv); };
      parser["Constraint"] = [this](const SV& sv) { return make_constraint(sv); };
      parser["Assertion"] = [this](const SV& sv) { return make_assertion(sv); };

      std::ifstream t(vnnlib_directory);
      if (t.is_open()) {
        std::string input((std::istreambuf_iterator<char>(t)),
                          std::istreambuf_iterator<char>());
        parser.parse(input.c_str());
        return true;
      }
      else {
        std::cerr << "Failed to open vnnlib file." << std::endl;
        error = true;
        return false;
      }
    }

    bool nparse() {
        std::ifstream input(onnx_model_directory, std::ios::in | std::ios::binary);
        onnx::ModelProto model;

        if (!model.ParseFromIstream(&input)) {
            std::cerr << "Failed to parse onnx file." << std::endl;
            error = true;
            return false;
        }

        const onnx::GraphProto& graph = model.graph();
        
#ifndef NDEBUG
        std::cout << "onnx model name: " << graph.name() << std::endl;
        std::cout << "number of nodes: " << graph.node_size() << std::endl;
        std::cout << "number of initializers (weights/biases): " << graph.initializer_size() << std::endl;
#endif 
        
// Create a map from tensor name to TensorProto for fast lookup
        // As long as the parameters (weights, biases, etc.) exist, the input_name will be stored in tensor_map
        std::unordered_map<std::string, onnx::TensorProto> tensor_map;
        for (const auto& initializer : graph.initializer()) {
            tensor_map[initializer.name()] = initializer;
        }

        // Shape of input.
        const onnx::ValueInfoProto& graph_input = graph.input(0);
        const auto& input_shape = graph_input.type().tensor_type().shape();  // <batch_size, num_input_channels, input_H, input_W>;
        size_t batch_size = input_shape.dim(0).dim_value();
        size_t input_channels = input_shape.dim().size() > 1 ? input_shape.dim(1).dim_value() : 1;
        size_t input_height = input_shape.dim().size() > 2 ? input_shape.dim(2).dim_value() : 1;
        size_t input_width = input_shape.dim().size() > 3 ? input_shape.dim(3).dim_value() : 1;
        size_t input_dimensions = batch_size * input_channels * input_height * input_width;  // number of input neurons.

        // Create an input layer.
        Layer input_layer;
        input_layer.id = layers.size();
        input_layer.type = LayerType::Input;
        input_layer.size = input_dimensions;
        input_layer.input_height = input_height;
        input_layer.input_width = input_width;
        if (!make_input_node(input_layer)) {
          std::cerr << "Failed to make input node." << std::endl;
          error = true;
          return false;
        }
        layers.push_back(input_layer);

        // Iterate over nodes in the network graph
        std::unordered_map<std::string, size_t> layer_index_map; // key: input node name, value: its layer index
        layer_index_map[graph.input()[0].name()] = input_layer.id;
        for (const auto& node : graph.node()) {
            Layer layer;
            layer.id = layers.size();
            layer.type = setLayerType(node);
#ifndef NDEBUG
            std::cout << "Node: " << node.output()[0] << "| OpType: " << node.op_type() << std::endl;
#endif
            if (layer.type == LayerType::Unknown) {
                std::cerr << "Unknown layer type: " << node.op_type() << std::endl;
                error = true;
                return false;
            }
            else if (layer.type == LayerType::Constant) { continue; }
            
            // Note: in some networks, there is no node name, but the output name is always well defined. 
            //       So we use output name to match the layer index except input layer.
            layer_index_map[node.output()[0]] = layer.id; 
            for (size_t i = 0; i < node.input().size(); ++i) {
                const std::string input_name = node.input()[i];
                if (tensor_map.find(input_name) != tensor_map.end()) {
                    const auto& tensor = tensor_map[input_name];
                    if (tensor.dims().size() == 1) {
                        layer.biases = extract1DTensorData(tensor);
                    }
                    else if (tensor.dims().size() == 2) {
                        extractIntAttributes(node, layer);
                        extractFloatAttributes(node, layer);
                        if (layer.type == LayerType::MatMul) layer.weights = extract2DTensorData(tensor, i == 1);
                        else if (layer.type == LayerType::Gemm) {
                            layer.transB = false;
                            layer.weights = extract2DTensorData(tensor, layer.transB);
                        }
                    }
                    else if (tensor.dims().size() == 4 && layer.type == LayerType::Sub) {
                        layer.sub_values = extract1DTensorData(tensor);
                        layer.input_height = layers[0].input_height;
                        layer.input_width = layers[0].input_width;
                        layer.source_layers.push_back(layer_index_map[input_name]);
                    }
                    else if (tensor.dims().size() == 4 && layer.type == LayerType::Div) {
                        layer.div_values = extract1DTensorData(tensor);
                        layer.input_height = layers[0].input_height;
                        layer.input_width = layers[0].input_width;
                        layer.source_layers.push_back(layer_index_map[input_name]);
                    }
                    else if (tensor.dims().size() == 4 && layer.type == LayerType::Conv) {
                        extractIntAttributes(node, layer);
                        layer.conv_weights = extract4DTensorData(tensor);
                        updateConvMaxPoolLayerInfo(layer, input_height, input_width);
                    }
                    else { 
                        std::cerr << "Unknown behavior!" << std::endl; 
                        error = true;
                        return false;
                    }
                }
                else if (layer.type == LayerType::Sub) { continue; } 
                else if (layer.type == LayerType::Div) { continue; }
                else if (layer.type == LayerType::Flatten) { layer.source_layers.push_back(layer_index_map[input_name]); } 
                else if (layer.type == LayerType::Relu) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::MaxPool) { 
                    updateConvMaxPoolLayerInfo(layer, input_height, input_width); 
                    layer.source_layers.push_back(layer_index_map[input_name]);
                } 
                else if (layer.type == LayerType::Gemm) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::MatMul) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::Conv) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::Add) { layer.source_layers.push_back(layer_index_map[input_name]); }  
                else if (layer.type == LayerType::Dropout) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::BatchNormalization){ layer.source_layers.push_back(layer_index_map[input_name]); } 
            }

#ifndef NDEBUG
            // The outputs of the node
            for (const auto& output_name : node.output()) {
                std::cout << "  Output: " << output_name << std::endl;
            }
#endif

            // Ibex requires all variables to be added before any constraint.
            // Pass 1: create variables for this layer only.
            setLayerSize(layer);
            make_neurons(layer, graph.output()[0].name() == node.output()[0].c_str());
            layers.push_back(layer);
        }
        // Pass 2: add constraints (all variables are now in the factory).
        for (size_t i = 1; i < layers.size(); ++i) {
          std::cout << "making node for layer " << i << std::endl;
            if (!make_node(layers[i])) {
                std::cerr << "Failed to make node for layer " << i << std::endl;
                error = true;
                return false;
            }
        }
        google::protobuf::ShutdownProtobufLibrary();
        return true;
    }

private:
    static ibex::ExprNode f(const std::any& any) { 
      return std::any_cast<ibex::ExprNode>(any); 
    }

    static ibex::NumConstraint* g(const std::any& any) { 
      return std::any_cast<ibex::NumConstraint*>(any); 
    }

    bool make_error(const SV& sv, const std::string& msg) {
      std::cerr << sv.line_info().first << ":" << sv.line_info().second << ":" << msg << std::endl;
      error = true;
      return false;
    }

    ibex::CtcCompo make_statements(const SV& sv) {
      std::cout << "sv = " << sv.token_to_string() << std::endl;

      std::vector<ibex::CtcUnion> ctc_vector;
      for (size_t i = 0; i < sv.size(); ++i) {
        try {
          ibex::CtcUnion* ctc = std::any_cast<ibex::CtcUnion*>(sv[i]);
          ctc_vector.push_back(*ctc);
        } catch (std::bad_any_cast) {
          std::cout << "bad any cast: i = " << i << std::endl;
          continue;
        }
      }
      ibex::Array<ibex::Ctc> andCons(ctc_vector.size());
      for (size_t i = 0; i < ctc_vector.size(); ++i) {
        andCons.set_ref(i, ctc_vector[i]);
      }
      ibex_solver.set_statements(ibex::CtcCompo(andCons));
      return ibex_solver.get_statements();
    }

    ibex::Variable make_variable_decl(const SV& sv) {
      std::string name = std::any_cast<std::string>(sv[0]);
      return ibex_solver.get_var(name);
    }

    ibex::NumConstraint* make_bound(const SV& sv) {
      std::string binary_operator = std::any_cast<std::string>(sv[0]);
      std::string name = std::any_cast<std::string>(sv[1]);
      ibex::NumConstraint* ctr = nullptr;

      std::cout << "making bound for " << name << " with binary operator " << binary_operator << std::endl;

      try{
        const auto& x = ibex_solver.get_var(name);
        std::cout << "x: " << x.symbol->name << std::endl;
        double value = std::any_cast<double>(sv[2]);
        if (binary_operator == "<=") {
          ctr = new ibex::NumConstraint(x, (x - value) <= 0);
        }
        else {
          assert (binary_operator == ">=");
          ctr = new ibex::NumConstraint(x, (x - value) >= 0);
        }
      } catch (std::bad_any_cast) {
        std::cerr << "Failed to make bound for " << name << std::endl;
        std::string name2 = std::any_cast<std::string>(sv[2]);
        ibex::Variable x(name.c_str());
        ibex::Variable x2(name2.c_str());
        if (binary_operator == "<=") {
          ctr = new ibex::NumConstraint(x, (x - x2) <= 0);
        }
        else {
          assert (binary_operator == ">=");
          ctr = new ibex::NumConstraint(x, (x - x2) >= 0);
        }
      }
      return ctr;
    }

    ibex::CtcCompo* make_constraint(const SV& sv) {
      std::string logic_operator = std::any_cast<std::string>(sv[0]);
      // Add each bound/constraint to the Ibex system so get_system() reflects all constraints
      for (size_t i = 1; i < sv.size(); ++i) {
        ibex_solver.create_ctr(*g(sv[i]));
      }
      ibex::Array<ibex::Ctc> hc4s(sv.size() - 1);
      for (size_t i = 1; i < sv.size(); ++i) {
        ibex::CtcHC4 hc4(*(g(sv[i])));
        hc4s.set_ref(i - 1, hc4);
      }

      return new ibex::CtcCompo(hc4s);
    }

    ibex::CtcUnion* make_assertion(const SV& sv) {
      if (sv.size() == 1) {
        std::cout << "making assertion for " << sv.token_to_string() << std::endl;
        auto ctc = *g(sv[0]);
        ibex_solver.create_ctr(ctc);
        ibex::CtcHC4 hc4(ctc);
        ibex::CtcUnion* andCons = new ibex::CtcUnion(hc4);
        return andCons;
      }
      else {
        // FIXME: this is not correct, not OR but AND.
        std::cout << "making assertion ... " << std::endl;
        std::string logic_operator = std::any_cast<std::string>(sv[0]); // OR
        // for (size_t i = 0; i < num_constraint_storage_.size(); ++i) {
        //   ibex_solver.create_ctr(*num_constraint_storage_[i]);
        // }
        // num_constraint_storage_.clear();
        ibex::Array<ibex::Ctc> ctcArray(sv.size() - 1);
        for (int i = 1; i < sv.size(); ++i) {
          ibex::CtcCompo* ctc = std::any_cast<ibex::CtcCompo*>(sv[i]);
          ctcArray.set_ref(i - 1, *ctc);
        }
        ibex::CtcUnion* or_contractor = new ibex::CtcUnion(ctcArray);
        return or_contractor;
      }
    }

    LayerType setLayerType(const onnx::NodeProto& node) {
      if (node.op_type() == "Sub") { return LayerType::Sub; } 
      else if (node.op_type() == "Div") { return LayerType::Div; } 
      else if (node.op_type() == "Constant") { return LayerType::Constant; } 
      else if (node.op_type() == "Flatten") { return LayerType::Flatten; } 
      else if (node.op_type() == "MatMul") { return LayerType::MatMul; } 
      else if (node.op_type() == "Add") { return LayerType::Add; } 
      else if (node.op_type() == "Gemm") { return LayerType::Gemm; } 
      else if (node.op_type() == "Conv") { return LayerType::Conv; } 
      else if (node.op_type() == "Relu") { return LayerType::Relu; } 
      else if (node.op_type() == "MaxPool") { return LayerType::MaxPool; }
      else if (node.op_type() == "Dropout") { return LayerType::Dropout; }
      else if (node.op_type() == "BatchNormalization") { return LayerType::BatchNormalization; }
      else { return LayerType::Unknown; }
    }

    bool setLayerSize(Layer& layer) {
      if (layer.type == LayerType::Sub) { layer.size = layer.sub_values.size(); }
      else if (layer.type == LayerType::Div) { layer.size = layer.div_values.size(); }
      else if (layer.type == LayerType::Constant) { return true; }
      else if (layer.type == LayerType::Flatten) { layer.size = layers[layer.source_layers[0]].size; }
      else if (layer.type == LayerType::MatMul) { layer.size = layer.weights.size(); }
      else if (layer.type == LayerType::Add) { layer.size = layer.biases.size(); }
      else if (layer.type == LayerType::Gemm) { layer.size = layer.weights.size(); }
      else if (layer.type == LayerType::Conv) { layer.size = layer.output_channels * layer.conv_output_height * layer.conv_output_width; }
      else if (layer.type == LayerType::Relu) { layer.size = layers[layer.source_layers[0]].size; }
      else if (layer.type == LayerType::MaxPool) { layer.size = layer.output_channels * layer.conv_output_height * layer.conv_output_width; }
      else if (layer.type == LayerType::Dropout) { layer.size = layers[layer.source_layers[0]].size; }
      else if (layer.type == LayerType::BatchNormalization) { layer.size = layers[layer.source_layers[0]].size; }
      else { return false; }
      return true;
    }

    void make_neurons(Layer& layer, bool isOutputLayer) {
      if (isOutputLayer){
          for (size_t i = 0; i < layer.size; ++i) {
              std::string name = "Y_" + std::to_string(i);
              ibex_solver.create_var(name);
              layer.neurons.push_back(name);
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
              std::string name = "X_" + std::to_string(layer.id) + "_" + std::to_string(i + 1);
              ibex_solver.create_var(name);
              layer.neurons.push_back(name);
          }
      }
      return;
    }

    bool make_node(Layer& layer) {
      if (layer.type == LayerType::Sub) { return make_sub_node(layer); } 
      else if (layer.type == LayerType::Div) { return make_div_node(layer); } 
      else if (layer.type == LayerType::Constant) { return make_constant_node(layer); } 
      else if (layer.type == LayerType::Flatten) { return make_flatten_node(layer); } 
      else if (layer.type == LayerType::MatMul) { return make_matmul_node(layer); } 
      else if (layer.type == LayerType::Add) { return make_add_node(layer); } 
      else if (layer.type == LayerType::Gemm) { return make_gemm_node(layer); } 
      else if (layer.type == LayerType::Conv) { return make_conv_node(layer); } 
      else if (layer.type == LayerType::Relu) { return make_relu_node(layer); } 
      else if (layer.type == LayerType::MaxPool) { return make_maxpool_node(layer); } 
      else if (layer.type == LayerType::Dropout) { return make_dropout_node(layer); } 
      else if (layer.type == LayerType::BatchNormalization) { return make_batch_normalization_node(layer); }
      else { return false; }
    }

    bool make_input_node(Layer& input_layer) {
      for (size_t i = 0; i < input_layer.size; ++i) {
          std::string name = "X_" + std::to_string(i);
          ibex_solver.create_var(name);
          input_layer.neurons.push_back(name);
      }
      return true;
    }

    bool make_sub_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.sub_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
              ibex_solver.create_eq_constraint(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
              int dim = i / (layer.input_height * layer.input_width);
              ibex_solver.create_eq_constraint(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]) - layer.sub_values[dim]);
          }
      }
      return true;
    }

    bool make_div_node(Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.div_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
              ibex_solver.create_eq_constraint(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
              int dim = i / (layer.input_height * layer.input_width);
              ibex_solver.create_eq_constraint(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]) / layer.div_values[dim]);
          }
      }
      return true;
    }

    bool make_flatten_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
          ibex_solver.create_eq_constraint(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]));
      }
      return true;
    }

    bool make_add_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
          // x = x + bias 
          ibex_solver.create_eq_constraint(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]) + layer.biases[i]);
      }
      return true;
    }

    bool make_matmul_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
          ibex::Variable& out = ibex_solver.get_var(layer.neurons[i]);
          const ibex::ExprNode* rhs = &(ibex_solver.get_var(src.neurons[0]) * layer.weights[i][0]);
          for (size_t j = 1; j < src.size; ++j)
            rhs = &((*rhs) + (ibex_solver.get_var(src.neurons[j]) * layer.weights[i][j]));
          ibex_solver.create_eq_constraint(out, *rhs);
      }
      return true;
    }

    bool make_gemm_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
          ibex::Variable& out = ibex_solver.get_var(layer.neurons[i]);
          const ibex::ExprNode* rhs = &(ibex_solver.get_var(src.neurons[0]) * layer.weights[i][0]);
          for (size_t j = 1; j < src.size; ++j)
            rhs = &((*rhs) + (ibex_solver.get_var(src.neurons[j]) * layer.weights[i][j]));
          rhs = &((*rhs) + layer.biases[i]);
          ibex_solver.create_eq_constraint(out, *rhs);
      }
      return true;
    }

    bool make_conv_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint 
          for (size_t j = 0; j < layers[layer.source_layers[0]].size; ++j) {
            // TODO: implement this 
          }
      }
      return true;
    }

    bool make_constant_node(const Layer& layer) { return true; }

    bool make_relu_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint 
          ibex_solver.create_relu_eq(ibex_solver.get_var(layer.neurons[i]), ibex_solver.get_var(layers[layer.source_layers[0]].neurons[i]));
      }
      return true;
    }

    bool make_maxpool_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint 
          for (size_t j = 0; j < layers[layer.source_layers[0]].size; ++j) {
              // TODO: implement this 
          }
      }
      return true;
    }

    bool make_dropout_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint 
          // TODO: implement this 
      }
      return true;
    }

    bool make_batch_normalization_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint 
          // TODO: implement this 
      }
      return true;
    }

    void extractIntAttributes(const onnx::NodeProto& node, Layer& layer) {
      for (const auto& attr : node.attribute()) {
        if (attr.ints_size() > 0) {
          const std::string& attr_name = attr.name();
          if (attr_name == "dilations") { layer.dilations = attr.ints()[0]; }
          else if (attr_name == "group") { layer.group = attr.ints()[0]; }
          else if (attr_name == "kernel_shape") {
            layer.kernel_height = attr.ints()[0];
            layer.kernel_width = attr.ints()[0];
          }
          else if (attr_name == "pads") { layer.pads = attr.ints()[0]; }
          else if (attr_name == "strides") { layer.strides = attr.ints()[0]; }
          else if (attr_name == "transA") { layer.transA = attr.ints()[0]; }
          else if (attr_name == "transB") { layer.transB = attr.ints()[0]; }
          else { std::cout << "Unknown int attribute " << std::endl; }
        }
      }

      return;
    }

  void extractFloatAttributes(const onnx::NodeProto& node, Layer& layer) {
    for (const auto& attr : node.attribute()) {
      if (attr.floats_size() > 0) {
        const std::string& attr_name = attr.name();
        if (attr_name == "alpha") { layer.alpha = attr.floats()[0]; }
        else if (attr_name == "epsilon") { layer.epsilon = attr.floats()[0]; }
        else { std::cout << "Unknown float attribute" << std::endl; }
      }
    } 

    return;
  }

  tensor1d extract1DTensorData(const onnx::TensorProto& tensor) {
    tensor1d data;

    if (tensor.float_data_size() > 0) {
      for (const auto& fd : tensor.float_data()) {
        data.push_back(fd);
      }
    } 
    else {
      std::string raw = tensor.raw_data();
      size_t num_elements = raw.size() / sizeof(float);
      data.resize(num_elements);
      std::memcpy(data.data(), raw.data(), raw.size());
    }

    return data;
  }

  void updateBiasTensor(Layer &layer) {
    if (layer.type == LayerType::Gemm || layer.type == LayerType::Add) {
      layer.size = layer.biases.size();
    }
    else if (layer.type == LayerType::Conv) {
      tensor1d expanded_biases; 
      expanded_biases.reserve(layer.size);
      size_t spatial_size = layer.conv_output_height * layer.conv_output_width;
      for (size_t i = 0; i < layer.biases.size(); ++i) {
        for (size_t j = 0; j < spatial_size; ++j) {
          expanded_biases.emplace_back(layer.biases[i]);
        }
      }
      layer.biases = expanded_biases;
    }

    return;
  }

  void updateConvMaxPoolLayerInfo(Layer &layer, size_t &input_height, size_t &input_width) {
    // <output_dim, input_dim, kernel_height, kernel_weight>
    layer.output_channels = layer.conv_weights.size();
    layer.input_channels = layer.conv_weights[0].size();
    layer.conv_input_height = input_height;
    layer.conv_input_width = input_width;
    layer.kernel_height = layer.conv_weights[0][0].size();
    layer.kernel_width = layer.conv_weights[0][0][0].size();
    layer.conv_output_height = (input_height + 2 * layer.pads - layer.kernel_height) / layer.strides + 1;
    layer.conv_output_width = (input_width + 2 * layer.pads - layer.kernel_width) / layer.strides + 1;
    
    input_height = static_cast<size_t>(std::floor((layer.conv_input_height + 2 * layer.pads - layer.dilations * (layer.kernel_height - 1) - 1) / layer.strides + 1));
    input_width = static_cast<size_t>(std::floor((layer.conv_input_width + 2 * layer.pads - layer.dilations * (layer.kernel_width - 1) - 1) / layer.strides + 1));
  
    return;
  }

  tensor2d extract2DTensorData(const onnx::TensorProto& tensor, const bool isTrans) {
    tensor1d flat_data = extract1DTensorData(tensor);

    // convert 1D tensor to 2D tensor
    // row: output, col: input
    size_t num_rows, num_cols;
    num_rows = tensor.dims(0);
    num_cols = tensor.dims(1);
    
    // allocate 2D tensor
    tensor2d data(num_rows, tensor1d(num_cols, 0.0f));
    for (size_t r = 0; r < num_rows; ++r) {
      for (size_t c = 0; c < num_cols; ++c) {
        data[r][c] = flat_data[r * num_cols + c];
      }
    }

    if (isTrans) {
      tensor2d data2(num_cols, tensor1d(num_rows, 0.0f));
      for (size_t r = 0; r < num_rows; ++r) {
        for (size_t c = 0; c < num_cols; ++c) {
          data2[c][r] = data[r][c];
        }
      }
      return data2;
    }

    return data;
  }

  tensor4d extract4DTensorData(const onnx::TensorProto& tensor) {
    // tensor4d data;
    tensor1d flat_data = extract1DTensorData(tensor);

    // Read dims
    if (tensor.dims_size() != 4)
      throw std::runtime_error("Tensor is not 4D");

    size_t C_out = tensor.dims(0);
    size_t C_in = tensor.dims(1);
    size_t kH = tensor.dims(2);
    size_t kW = tensor.dims(3);

    // Allocate 4D tensor
    tensor4d data(C_out, tensor3d(C_in, tensor2d(kH, tensor1d(kW, 0.0f))));

    // Fill data
    size_t idx = 0;
    for (size_t oc = 0; oc < C_out; ++oc) {
      for (size_t ic = 0; ic < C_in; ++ic) {
        for (size_t h = 0; h < kH; ++h) {
          for (size_t w = 0; w < kW; ++w) {
            data[oc][ic][h][w] = flat_data[idx++];
          }
        }
      }
    }

    return data;
  }

  tensor2d convert4Dto2DTensor(const tensor4d& weights, size_t input_H, size_t input_W, size_t strides, size_t pads) {
    const size_t output_channels = weights.size();
    const size_t input_channels = weights[0].size();
    const size_t kernel_H = weights[0][0].size();
    const size_t kernel_W = weights[0][0][0].size();

    const size_t output_H = (input_H + 2 * pads - kernel_H) / strides + 1;
    const size_t output_W = (input_W + 2 * pads - kernel_W) / strides + 1;

    const size_t input_size = input_channels * input_H * input_W;
    const size_t output_size = output_channels * output_H * output_W;

    tensor2d result_weights(output_size, tensor1d(input_size, 0.0f));
    size_t row = 0;
    for (size_t oc = 0; oc < output_channels; ++oc) {
      for (size_t oh = 0; oh < output_H; ++oh) {
        for (size_t ow = 0; ow < output_W; ++ow) {
          // bounds check for row (defensive)
          if (row >= output_size) {
            std::cerr << "ERROR: row >= output_size: row=" << row
                      << " output_size=" << output_size << std::endl;
            assert(false);
          }

          for (size_t ic = 0; ic < input_channels; ++ic) {
            for (size_t kh = 0; kh < kernel_H; ++kh) {
              for (size_t kw = 0; kw < kernel_W; ++kw) {
                // use signed integers for intermediate coordinates
                int ih = static_cast<int>(oh * strides) + static_cast<int>(kh) - static_cast<int>(pads);
                int iw = static_cast<int>(ow * strides) + static_cast<int>(kw) - static_cast<int>(pads);

                // only write when ih/iw inside input bounds
                if (ih >= 0 && ih < static_cast<int>(input_H) && iw >= 0 && iw < static_cast<int>(input_W)) {
                  size_t col = ic * (input_H * input_W) + static_cast<size_t>(ih) * input_W + static_cast<size_t>(iw);

                  // defensive check for col bounds
                  if (col >= input_size) {
                    std::cerr << "ERROR: computed col out of range: col=" << col
                              << " input_size=" << input_size
                              << " (oc,ic,oh,ow,kh,kw)=(" << oc << "," << ic
                              << "," << oh << "," << ow << "," << kh << ","
                              << kw << ")\n";
                    assert(false);
                  }

                  // write weight value
                  result_weights[row][col] = weights[oc][ic][kh][kw];
                }
              }
            }
          }
          ++row;
        }
      }
    }
    std::cout << "after converting 4d tensor to 2d tensor\n";
    return result_weights;
  }
};
} // namespace jet
#endif // PARSER_HPP    