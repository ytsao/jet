// Copyright 2026 Yi-Nung Tsao

#ifndef Z3_HPP
#define Z3_HPP

#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <unordered_map>
#include <string>
#include <iostream>
#include <fstream>
#include <stdexcept>

#include "onnx-1.15.0/onnx.proto3.pb.h"
#include <google/protobuf/message_lite.h>
#include "z3++.h"
#include "peglib.h"

#include "network.hpp"
#include "onnx_cnn.hpp"

namespace jet {

// z3's reals are exact rationals, but std::to_string() prints a double with
// only 6 digits after the point, so pushing a vnnlib bound or an onnx weight
// through it silently rounds the problem into a *different* problem -- enough
// to flip sat/unsat when a constraint sits near zero. Every finite float or
// double is a dyadic rational num * 2^e, so we hand z3 exactly that instead:
// the shifted integer when e >= 0, and "num/2^-e" otherwise (Z3_mk_numeral
// accepts the "numerator/denominator" form). Note a float widens to double
// exactly, so the same path is lossless for the float32 tensors in Layer.

// Double a non-negative decimal integer string.
inline std::string decimal_twice(const std::string& d) {
  std::string r;
  r.reserve(d.size() + 1);
  int carry = 0;
  for(auto it = d.rbegin(); it != d.rend(); ++it) {
    const int n = (*it - '0') * 2 + carry;
    r.push_back(static_cast<char>('0' + n % 10));
    carry = n / 10;
  }
  if(carry != 0) { r.push_back(static_cast<char>('0' + carry)); }
  return std::string(r.rbegin(), r.rend());
}

// 2^n as a decimal integer string (n can exceed any built-in integer width:
// a subnormal double needs 2^1074).
inline std::string decimal_pow2(unsigned n) {
  std::string r = "1";
  for(unsigned i = 0; i < n; ++i) { r = decimal_twice(r); }
  return r;
}

// The exact value of `v` as a z3 real. Use this instead of
// ctx.real_val(std::to_string(v).c_str()).
inline z3::expr exact_real(z3::context& ctx, double v) {
  if(v == 0.0) { return ctx.real_val(0); }
  // There is no infinite z3 real; a vnnlib +-inf bound has to be dropped by
  // the caller rather than turned into a numeral.
  if(!std::isfinite(v)) {
    throw std::runtime_error("exact_real: " + std::to_string(v) + " is not a finite real");
  }
  int e;
  const double m = std::frexp(v, &e); // v = m * 2^e, with 0.5 <= |m| < 1
  // ldexp(m, DBL_MANT_DIG) is an exact integer for every finite double, and
  // |num| < 2^53 so it always fits an int64_t (and negating it is safe).
  int64_t num = static_cast<int64_t>(std::ldexp(m, DBL_MANT_DIG));
  e -= DBL_MANT_DIG;
  const bool negative = num < 0;
  std::string digits = std::to_string(negative ? -num : num);
  if(e >= 0) {
    for(int i = 0; i < e; ++i) { digits = decimal_twice(digits); }
  }
  else {
    digits += "/" + decimal_pow2(static_cast<unsigned>(-e));
  }
  if(negative) { digits.insert(digits.begin(), '-'); }
  return ctx.real_val(digits.c_str());
}

class Z3 {
  using SV = peg::SemanticValues;

  z3::context ctx;
  z3::solver solver;
  std::vector<Layer> layers;
  std::map<std::string, z3::expr> variable_map;
  const std::string& vnnlib_directory;
  const std::string& onnx_model_directory;
  bool error;
public:
  Z3(const std::string& vnnlib_directory, const std::string& onnx_model_directory):
    vnnlib_directory(vnnlib_directory),
    onnx_model_directory(onnx_model_directory),
    error(false),
    solver(ctx)
  {}
  ~Z3() {}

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

public:
  void create_var(const std::string& name) {
    if (variable_map.find(name) != variable_map.end()) {
      return;
    }
    z3::expr x = ctx.real_const(name.c_str());
    variable_map.emplace(name, x);
  }

  z3::expr& get_var(const std::string& name) {
    if (variable_map.find(name) == variable_map.end()) {
      create_var(name);
    }
    return variable_map.find(name)->second;
  }

  void write(const char* filename) {
    std::string smt_string = solver.to_smt2();
    std::ofstream out(filename);
    out << smt_string;
    out.close();
  }

  bool solve(const double timeout, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& result_csv) {
    std::string result = "";
    std::string runtime = "";

    solver.set("timeout", (unsigned int)timeout);
    z3::check_result status = solver.check();
    z3::stats stats = solver.statistics();
    for (unsigned i = 0; i < stats.size(); i++) {
      if (std::string(stats.key(i)) == "time") {
        runtime = std::to_string(stats.double_value(i));
      }
    }
    if (status == z3::sat) { result = "sat"; }
    else if (status == z3::unsat) { result = "unsat"; }
    else if (status == z3::unknown) { 
      std::string reason = solver.reason_unknown();
      if (reason == "timeout") result = "timeout";
      else result = "unknown"; 
    }
    else { 
      std::cout << "The status did not be defined " << status << std::endl;
    }
    std::cout << "result: " << result << " runtime: " << runtime << std::endl;

    result_csv << onnx_path << "," << vnnlib_path << "," << result << "," << runtime << std::endl;
    return result == "sat" ? true : false;
  }

private:
    bool pparse() {
      peg::parser parser(R"(
				Statements    <- (DeclareVar / Assertion / Comment)+

				Integer       <- < [+-]?[0-9]+ >
				 Real           <- < ('inf' / '-inf' /
                    [+-]?[0-9]+ ('.' [0-9]*)? ([Ee][+-]?[0-9]+)? ) >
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

      // Report *where* a file stops being understood, rather than failing mute.
      parser.set_logger([this](size_t line, size_t col, const std::string& msg) {
        std::cerr << vnnlib_directory << ":" << line << ":" << col
                  << ": vnnlib syntax error: " << msg << std::endl;
      });

      std::ifstream t(vnnlib_directory);
      if (t.is_open()) {
        std::string input((std::istreambuf_iterator<char>(t)),
                          std::istreambuf_iterator<char>());
        // The result of parse() must be checked. peglib runs each rule's
        // semantic action as soon as that rule matches, so a parse that dies
        // partway through a file leaves behind a *partially built* model:
        // every constraint before the failure point is asserted, and
        // everything after it is silently gone — usually including the output
        // property, without which the formula is trivially satisfiable and
        // the instance comes back as a bogus "sat". Discard the model instead
        // of answering from it (jet.cpp skips solve() when execute() returns
        // false). Returning `true` unconditionally also swallowed any error
        // flagged while building the assertions, so report that too.
        if (!parser.parse(input.c_str())) {
          std::cerr << "Failed to parse vnnlib file '" << vnnlib_directory
                    << "'; refusing to solve a partially built model." << std::endl;
          error = true;
          return false;
        }
        return !error;
      }
      else {
        std::cerr << "Failed to open vnnlib file." << std::endl;
        error = true;
        return false;
      }
    }

    bool nparse() {
        std::ifstream input(onnx_model_directory, std::ios::in | std::ios::binary);
        onnx::ModelProto network;
        std::cout << "onnx model directory: " << onnx_model_directory << std::endl;
        if (!input.is_open()) {
            std::cerr << "Failed to open onnx file: " << onnx_model_directory << std::endl;
            error = true;
            return false;
        }
        if (!network.ParseFromIstream(&input)) {
            std::cerr << "Failed to parse onnx file." << std::endl;
            error = true;
            return false;
        }

        const onnx::GraphProto& graph = network.graph();

#ifndef NDEBUG
        std::cout << "onnx model name: " << graph.name() << std::endl;
        std::cout << "number of nodes: " << graph.node_size() << std::endl;
        std::cout << "number of initializers (weights/biases): " << graph.initializer_size() << std::endl;
#endif

        // Initializers and the values of the Constant nodes, by pointer into `network` (no copy of the weights).
        cnn::TensorMap tensor_map;
        cnn::collect_tensors(graph, tensor_map);

        // Shape of input.
        // Not graph.input(0): with ir_version < 4 the initializers are listed among the inputs too.
        const onnx::ValueInfoProto* graph_input_ptr = cnn::graph_input(graph);
        if (graph_input_ptr == nullptr) {
            std::cerr << "The onnx graph has no input." << std::endl;
            error = true;
            return false;
        }
        const onnx::ValueInfoProto& graph_input = *graph_input_ptr;
        const auto& input_shape = graph_input.type().tensor_type().shape();  // <batch_size, num_input_channels, input_H, input_W>;
	      size_t batch_size = input_shape.dim(0).dim_value() != 0 ? input_shape.dim(0).dim_value() : 1;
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
        if (!cnn::input_shape(graph_input, input_layer.shape) || cnn::numel(input_layer.shape) != static_cast<int64_t>(input_dimensions)) {
            input_layer.shape = {1, static_cast<int64_t>(input_dimensions)};
        }
        if (!make_input_node(input_layer)) {
          std::cerr << "Failed to make input node." << std::endl;
          error = true;
          return false;
        }
        layers.push_back(input_layer);

        // Iterate over nodes in the network graph
        std::unordered_map<std::string, size_t> layer_index_map; // key: input node name, value: its layer index
        layer_index_map[graph_input.name()] = input_layer.id;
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
            if (cnn::handled_here(layer.type)) {
                // Conv / Flatten / Reshape / Dropout / Identity: see onnx_cnn.hpp.
                std::string err;
                if (!cnn::parse_layer(node, tensor_map, layer_index_map, layers, layer, err)) {
                    std::cerr << "Layer " << node.output()[0] << ": " << err << std::endl;
                    error = true;
                    return false;
                }
            }
            else
            for (size_t i = 0; i < node.input().size(); ++i) {
                const std::string input_name = node.input()[i];
                if (tensor_map.find(input_name) != tensor_map.end()) {
                    const auto& tensor = *tensor_map.at(input_name);
                    if (tensor.dims().size() == 1) {
                        layer.biases = extract1DTensorData(tensor);
                        updateBiasTensor(layer);
                    }
                    else if (tensor.dims().size() == 2) {
                        extractNNIntAttributes(node, layer);
                        extractNNFloatAttributes(node, layer);
                        // if (layer.type == LayerType::MatMul) layer.weights = extract2DTensorData(tensor, i == 1);
                        // else if (layer.type == LayerType::Gemm) {
                        //     layer.transB = false;
                        //     layer.weights = extract2DTensorData(tensor, layer.transB);
                        // }
                        layer.weights = extract2DTensorData(tensor, layer.transB);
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
                else if (layer.type == LayerType::Gemm) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::MatMul) { layer.source_layers.push_back(layer_index_map[input_name]); }
                else if (layer.type == LayerType::Add) { layer.source_layers.push_back(layer_index_map[input_name]); }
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
            if (!cnn::handled_here(layer.type)) {
                std::string err;
                if (!cnn::infer_shape(layer, layers, err)) {
                    std::cerr << "Layer " << node.output()[0] << ": " << err << std::endl;
                    error = true;
                    return false;
                }
            }
            make_neurons(layer, graph.output()[0].name() == node.output()[0].c_str());
            layers.push_back(layer);
        }
        // Pass 2: add constraints (all variables are now in the factory).
        for (size_t i = 1; i < layers.size(); ++i) {
            if (!make_node(layers[i])) {
                std::cerr << "Failed to make node for layer " << i << std::endl;
                error = true;
                return false;
            }
        }
        // The model holds its own copy of the coefficients.
        cnn::release_parameters(layers);
        google::protobuf::ShutdownProtobufLibrary();
        return true;
    }

private:
    static z3::expr f(const std::any& any) {
      return std::any_cast<z3::expr>(any);
    }

    static std::vector<z3::expr> g(const std::any& any) {
      return std::any_cast<std::vector<z3::expr>>(any);
    }

    bool make_error(const SV& sv, const std::string& msg) {
      std::cerr << sv.line_info().first << ":" << sv.line_info().second << ":" << msg << std::endl;
      error = true;
      return false;
    }

    bool make_statements(const SV& sv) {
      std::cout << "--------------------------------" << std::endl;
      std::cout << "sv = " << sv.token_to_string() << std::endl;
      std::cout << "--------------------------------" << std::endl;
      return true;
    }

    z3::expr& make_variable_decl(const SV& sv) {
      std::string name = std::any_cast<std::string>(sv[0]);
      return get_var(name);
    }

    z3::expr make_bound(const SV& sv) {
      std::string binary_operator = std::any_cast<std::string>(sv[0]);
      std::string name = std::any_cast<std::string>(sv[1]);

      try{
        z3::expr value = exact_real(ctx, std::any_cast<double>(sv[2]));
        const auto& x = get_var(name);
        if (binary_operator == "<=") {
          return x <= value;
        }
        else {
          assert (binary_operator == ">=");
          return x >= value;
        }
      } catch (const std::bad_any_cast& e) {
        std::string name2 = std::any_cast<std::string>(sv[2]);
        const auto& x = get_var(name);
        const auto& x2 = get_var(name2);
        if (binary_operator == "<=") {
          return x <= x2;
        }
        else {
          assert (binary_operator == ">=");
          return x >= x2;
        }
      }
    }

    std::vector<z3::expr> make_constraint(const SV& sv) {
      std::string logic_operator = std::any_cast<std::string>(sv[0]); // AND
      std::vector<z3::expr> exprs;
      for (size_t i = 1; i < sv.size(); ++i) {
        exprs.push_back(f(sv[i]));
      }
      return exprs;
    }

    void make_assertion(const SV& sv) {
      if (sv.size() == 1) {
        solver.add(f(sv[0]));
      }
      else {
        std::string logic_operator = std::any_cast<std::string>(sv[0]); // OR
        z3::expr dnf = ctx.bool_val(false);
        for (int i = 1; i < sv.size(); ++i) {
          std::vector<z3::expr> exprs = g(sv[i]);
          if(exprs.empty()) continue;
          z3::expr conj = exprs[0];
          for (int j = 1; j < exprs.size(); ++j) {
            conj = conj && exprs[j];
          }
          dnf = dnf || conj;
        }
        solver.add(dnf);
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
      else if (node.op_type() == "Relu") { return LayerType::Relu; }
      else if (node.op_type() == "Conv") { return LayerType::Conv; }
      else if (node.op_type() == "Reshape") { return LayerType::Reshape; }
      else if (node.op_type() == "Dropout") { return LayerType::Dropout; }
      else if (node.op_type() == "Identity") { return LayerType::Identity; }
      else { return LayerType::Unknown; }
    }

    bool setLayerSize(Layer& layer) {
      if (layer.type == LayerType::Sub) { layer.size = layer.sub_values.size(); }
      else if (layer.type == LayerType::Div) { layer.size = layer.div_values.size(); }
      else if (layer.type == LayerType::Constant) { return true; }
      else if (layer.type == LayerType::Flatten) { layer.size = layers[layer.source_layers[0]].size; }
      else if (layer.type == LayerType::MatMul) { layer.size = layer.weights[0].size(); }
      else if (layer.type == LayerType::Add) { layer.size = layers[layer.source_layers[0]].size; }
      else if (layer.type == LayerType::Gemm) { layer.size = layer.weights[0].size(); }
      else if (layer.type == LayerType::Relu) { layer.size = layers[layer.source_layers[0]].size; }
      else if (cnn::handled_here(layer.type)) { return true; } // sized by cnn::parse_layer
      else { return false; }
      return true;
    }

    void make_neurons(Layer& layer, bool isOutputLayer) {
      // Flatten/Reshape/Dropout/Identity change neither the values nor their order: reuse the source's
      // variables (no new variable, no equality), unless the layer is the output, whose variables are the Y_i.
      if (cnn::is_passthrough(layer.type) && !isOutputLayer) {
        layer.neurons = layers[layer.source_layers[0]].neurons;
        layer.passthrough = true;
        return;
      }
      if (isOutputLayer){
          for (size_t i = 0; i < layer.size; ++i) {
              std::string name = "Y_" + std::to_string(i);
              create_var(name);
              layer.neurons.push_back(name);
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
              std::string name = "X_" + std::to_string(layer.id) + "_" + std::to_string(i + 1);
              create_var(name);
              layer.neurons.push_back(name);
          }
      }
      return;
    }

    bool make_node(Layer& layer) {
      if (layer.passthrough) { return true; }
      if (layer.type == LayerType::Conv) { return make_conv_node(layer); }
      // A Flatten/Reshape/Dropout/Identity that is the output of the graph: Y_i == source_i.
      if (cnn::is_passthrough(layer.type)) { return make_flatten_node(layer); }
      if (layer.type == LayerType::Sub) { return make_sub_node(layer); }
      else if (layer.type == LayerType::Div) { return make_div_node(layer); }
      else if (layer.type == LayerType::Constant) { return make_constant_node(layer); }
      else if (layer.type == LayerType::Flatten) { return make_flatten_node(layer); }
      else if (layer.type == LayerType::MatMul) { return make_matmul_node(layer); }
      else if (layer.type == LayerType::Add) { return make_add_node(layer); }
      else if (layer.type == LayerType::Gemm) { return make_gemm_node(layer); }
      else if (layer.type == LayerType::Relu) { return make_relu_node(layer); }
      else { return false; }
    }

    bool make_input_node(Layer& input_layer) {
      // std::map<std::string, std::pair<std::string, std::string>> circle_map = {
      //   {"X_4", {"X_2", "X_3"}},
      //   {"X_9", {"X_5", "X_7"}},
      //   {"X_10", {"X_6", "X_8"}},
      //   {"X_19", {"X_15", "X_17"}},
      //   {"X_20", {"X_16", "X_18"}},
      //   {"X_29", {"X_27", "X_28"}},
      //   {"X_34", {"X_30", "X_32"}},
      //   {"X_35", {"X_31", "X_33"}},
      //   {"X_44", {"X_40", "X_42"}},
      //   {"X_45", {"X_41", "X_43"}}
      // };

      for (size_t i = 0; i < input_layer.size; ++i) {
          std::string name = "X_" + std::to_string(i);
          create_var(name);
          input_layer.neurons.push_back(name);

          // if (circle_map.find(name) != circle_map.end()) {
          //   solver.add(get_var(circle_map[name].first) * get_var(circle_map[name].first) + get_var(circle_map[name].second) * get_var(circle_map[name].second) == 1);
          // }
      }
      return true;
    }

    bool make_sub_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.sub_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
            solver.add(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
            int dim = i / (layer.input_height * layer.input_width);
            solver.add(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]) - exact_real(ctx, layer.sub_values[dim]));
          }
      }
      return true;
    }

    bool make_div_node(Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.div_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
            solver.add(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
            int dim = i / (layer.input_height * layer.input_width);
            solver.add(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]) / exact_real(ctx, layer.div_values[dim]));
          }
      }
      return true;
    }

    bool make_flatten_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
        // create eq constraint
        solver.add(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]));
      }
      return true;
    }

    bool make_add_node(const Layer& layer) {
      assert(layer.source_layers.size() > 0);
      if(layer.source_layers.size() == 1) {
        for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
          // x = x + bias
          solver.add(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]) + exact_real(ctx, layer.biases[i]));
        }
      }
      else {
        for(size_t i = 0; i < layer.size; ++i) {
          z3::expr& out = get_var(layer.neurons[i]);
          z3::expr expr = ctx.real_val("0.0");
          for(size_t sidx = 0; sidx < layer.source_layers.size(); ++sidx) {
            expr = expr + get_var(layers[layer.source_layers[sidx]].neurons[i]);
          }
          solver.add(expr == out);
        }
      }
      return true;
    }

    bool make_matmul_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      // One n-ary sum per row (z3::sum) instead of a chain of binary additions, and no term for a zero
      // weight: each term costs Z3 a few hundred bytes, which adds up after a Conv (e.g. malbeware's
      // Gemm reads 61504 inputs).
      std::vector<z3::expr> in;
      in.reserve(src.size);
      for (size_t j = 0; j < src.size; ++j) { in.push_back(get_var(src.neurons[j])); }
      for (size_t i = 0; i < layer.size; ++i) {
          z3::expr& out = get_var(layer.neurons[i]);
          z3::expr_vector terms(ctx);
          for (size_t j = 0; j < src.size; ++j) {
            if (layer.weights[j][i] != 0.0f) { terms.push_back(exact_real(ctx, layer.weights[j][i]) * in[j]); }
          }
          solver.add((terms.empty() ? ctx.real_val(0) : z3::sum(terms)) == out);
      }
      return true;
    }

    bool make_gemm_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      // As make_matmul_node: one n-ary sum per row, no term for a zero weight.
      std::vector<z3::expr> in;
      in.reserve(src.size);
      for (size_t j = 0; j < src.size; ++j) { in.push_back(get_var(src.neurons[j])); }
      for (size_t i = 0; i < layer.size; ++i) {
          z3::expr& out = get_var(layer.neurons[i]);
          z3::expr_vector terms(ctx);
          for (size_t j = 0; j < src.size; ++j) {
            if (layer.weights[j][i] != 0.0f) { terms.push_back(exact_real(ctx, layer.weights[j][i]) * in[j]); }
          }
          terms.push_back(exact_real(ctx, layer.biases[i]));
          solver.add(z3::sum(terms) == out);
      }
      return true;
    }

    // Conv: one equation per output neuron, out == b_o + sum w * in over the kernel positions inside the
    // input (cnn::for_each_term), built on the fly from the flat kernel -- no lowered matrix. The exact
    // rational of every kernel weight is made once (z3 shares the numeral), the source variables are looked
    // up once, and each row is a single n-ary sum (z3::sum) rather than a chain of binary additions.
    bool make_conv_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      std::vector<z3::expr> in;
      in.reserve(src.size);
      for (size_t s = 0; s < src.size; ++s) { in.push_back(get_var(src.neurons[s])); }
      std::vector<z3::expr> w;
      w.reserve(layer.conv_kernel.size());
      for (float v : layer.conv_kernel) { w.push_back(exact_real(ctx, v)); }
      for (size_t j = 0; j < layer.size; ++j) {
        z3::expr_vector terms(ctx);
        cnn::for_each_term(layer, j, [&](size_t s, size_t k) { terms.push_back(w[k] * in[s]); });
        const float b = layer.biases[cnn::channel_of(layer, j)];
        z3::expr rhs = terms.empty() ? exact_real(ctx, b) : (b == 0.0f ? z3::sum(terms) : z3::sum(terms) + exact_real(ctx, b));
        solver.add(get_var(layer.neurons[j]) == rhs);
      }
      return true;
    }

    bool make_constant_node(const Layer& layer) { return true; }

    bool make_relu_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
        z3::expr& out = get_var(layer.neurons[i]);
        solver.add(out == z3::max(get_var(layers[layer.source_layers[0]].neurons[i]), ctx.real_val(0)));
      }
      return true;
    }

    void extractNNIntAttributes(const onnx::NodeProto& node, Layer& layer) {
      for (const auto& attr : node.attribute()) {
        const std::string& attr_name = attr.name();

        if (attr_name == "transB") { layer.transB = attr.i(); }
        else if (attr_name == "transA") { layer.transA = attr.i(); }
        else if (attr_name == "group") { layer.group = attr.i(); }

        if (attr.ints_size() > 0) {
          if (attr_name == "dilations") { extractNNIntArrayAttributes(attr, layer.dilations); }
          else if (attr_name == "kernel_shape") { extractNNIntArrayAttributes(attr, layer.kernel_shape); }
          else if (attr_name == "pads") { extractNNIntArrayAttributes(attr, layer.pads); }
          else if (attr_name == "strides") { extractNNIntArrayAttributes(attr, layer.strides); }
        } 
      }

      return;
    }

    void extractNNIntArrayAttributes(const onnx::AttributeProto& attr, tensor1d& data) {
      size_t size = attr.ints_size();
      for (size_t i = 0; i < size; ++i) {
        data.push_back(attr.ints()[i]);
      }
      return;
    }

  void extractNNFloatAttributes(const onnx::NodeProto& node, Layer& layer) {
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
    layer.conv_output_height = (input_height + layer.pads[0] + layer.pads[2] - layer.kernel_shape[0]) / layer.strides[0] + 1;
    layer.conv_output_width = (input_width + layer.pads[1] + layer.pads[3] - layer.kernel_shape[1]) / layer.strides[1] + 1;
    
    input_height = std::floor((layer.conv_input_height + layer.pads[0] + layer.pads[2] - layer.dilations[0] * (layer.kernel_shape[0] - 1) - 1) / layer.strides[0] + 1);
    input_width = std::floor((layer.conv_input_width + layer.pads[1] + layer.pads[3] - layer.dilations[1] * (layer.kernel_shape[1] - 1) - 1) / layer.strides[1] + 1);
  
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
#endif
