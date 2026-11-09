// Copyright 2026 Yi-Nung Tsao
#ifndef GUROBI_HPP
#define GUROBI_HPP

#include <cassert>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <unordered_map>
#include <string>
#include <iostream>
#include <fstream>

#include "onnx-1.15.0/onnx.proto3.pb.h"
#include <google/protobuf/message_lite.h>
#include "gurobi_c++.h"
#include "peglib.h"

#include "network.hpp"

namespace jet {

class GUROBI {
  using SV = peg::SemanticValues;

  GRBEnv env;
  GRBModel model;
  std::vector<Layer> layers;
  std::map<std::string, GRBVar> variable_map;
  const std::string& vnnlib_directory;
  const std::string& onnx_model_directory;
  bool error;
  // Set once nparse() has finished encoding the ONNX graph, so get_var() can
  // tell "declare this neuron" from "the vnnlib mentions an unknown variable".
  bool network_built = false;
public:
  GUROBI(const std::string& vnnlib_directory, const std::string& onnx_model_directory):
    vnnlib_directory(vnnlib_directory),
    onnx_model_directory(onnx_model_directory),
    error(false),
    env(),
    model(env)
  {
    // env.set("LogFile", "gurobi_test.log");
    // env.start();
    model.set(GRB_StringAttr_ModelName, "Gurobi_Verify");
  }
  ~GUROBI() {}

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
    variable_map[name] = model.addVar(-GRB_INFINITY, GRB_INFINITY, 0, GRB_CONTINUOUS, name);
  }

  GRBVar& get_var(const std::string& name) {
    if (variable_map.find(name) == variable_map.end()) {
      // Once the network is encoded, every variable the vnnlib file can
      // legitimately mention (X_i, Y_i) already exists. Creating a missing
      // one on the fly gives it the default free range [-GRB_INFINITY,
      // GRB_INFINITY], which makes the postcondition satisfiable by
      // construction and silently turns a hole in the ONNX encoding into a
      // wrong "sat" verdict — so flag it instead and let pparse() fail the
      // instance (jet.cpp skips solve() when execute() returns false).
      if (network_built) {
        std::cerr << "Variable '" << name << "' is used by the vnnlib file but was never created by the ONNX encoding." << std::endl;
        error = true;
      }
      create_var(name);
    }
    return variable_map[name];
  }

  void write(const char* filename) {
    model.update();
    model.write(filename);
  }

  bool solve(const double timeout, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& result_csv) {
    std::string result = "";
    std::string runtime = "";

    model.set(GRB_DoubleParam_TimeLimit, timeout);
    model.set(GRB_IntParam_NonConvex, 2); // 2 代表允許 Gurobi 使用非凸 MINLP 算法來求解
    // model.set(GRB_IntParam_Presolve, 0);
    model.optimize();
    runtime = std::to_string(model.get(GRB_DoubleAttr_Runtime));

    int status = model.get(GRB_IntAttr_Status);

    if (status == GRB_OPTIMAL) { result = "sat"; }
    else if (status == GRB_INFEASIBLE) { result = "unsat"; }
    else if (status == GRB_UNBOUNDED) { result = "unknown"; }
    else if (status == GRB_TIME_LIMIT) { result = "timeout"; }
    std::cout << status << std::endl;

    result_csv << onnx_path << "," << vnnlib_path << "," << result << "," << runtime << std::endl;
    return result == "sat" ? true : false;
  }

private:
    bool pparse() {
      peg::parser parser(R"(
				Statements    <- (DeclareVar / Assertion / Comment)+

				Integer       <- < [+-]?[0-9]+ >
				# A fractional part and an exponent may appear *together*: the
				# previous rule allowed only one or the other, so a literal like
				# "-7.213285775060875e-05" (966 of the safenlp_2024 vnnlib files
				# use that form) matched just "-7.213285775060875" and left "e-05"
				# behind, failing the enclosing Bound and aborting the parse
				# mid-file -- which, with the parse result unchecked, silently
				# dropped every constraint after that point (see pparse below).
				Real          <- < [+-]? ( 'inf'
														/ [0-9]+ '.' [0-9]* ([Ee][+-]?[0-9]+)?
														/ [0-9]+ [Ee][+-]?[0-9]+
														/ '.' [0-9]+ ([Ee][+-]?[0-9]+)? ) >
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
      // token_to_number<double>() reads via std::istringstream, which fails
      // on "inf"/"-inf" and then leaves the value at 0 — so an unbounded
      // vnnlib bound like "(assert (<= X_0 inf))" silently became "X_0 <= 0".
      // literal_to_double() below uses strtod (which does understand inf),
      // maps it to +-GRB_INFINITY, and reports anything it cannot read.
      parser["Integer"] = [this](const SV& sv) { return literal_to_double(sv.token_to_string()); };
      parser["Real"] = [this](const SV& sv) { return literal_to_double(sv.token_to_string()); };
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
        // every constraint before the failure point is in the model, and
        // everything after it is silently gone — usually including the output
        // property, which reduces the MIP to the network equations alone.
        // That is trivially feasible, so Gurobi reports GRB_OPTIMAL and the
        // instance comes back as "sat" (see solve()) in a fraction of a
        // second. Discard the model instead of answering from it (jet.cpp
        // skips solve() when execute() returns false).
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

// Create a map from tensor name to TensorProto for fast lookup
        // As long as the parameters (weights, biases, etc.) exist, the input_name will be stored in tensor_map
        std::unordered_map<std::string, onnx::TensorProto> tensor_map;
        for (const auto& initializer : graph.initializer()) {
            tensor_map[initializer.name()] = initializer;
        }

        // Shape of input.
        const onnx::ValueInfoProto& graph_input = graph.input(0);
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
        google::protobuf::ShutdownProtobufLibrary();
        network_built = true;
        return true;
    }

private:
    static GRBTempConstr f(const std::any& any) {
      return std::any_cast<GRBTempConstr>(any);
    }

    static std::vector<GRBTempConstr> g(const std::any& any) {
      return std::any_cast<std::vector<GRBTempConstr>>(any);
    }

    // Converts a vnnlib numeric literal to the double Gurobi will use.
    //
    // Note this is *not* exact and cannot be: Gurobi solves in floating
    // point with feasibility tolerances, so a bound is inevitably the
    // nearest double to the decimal written in the file (off by up to half
    // an ULP, in either direction). That is a limitation of the backend, not
    // something the parser can fix — the scip backend keeps the literal as
    // text and builds an exact rational, and the ibex backend brackets it
    // with a directed-rounding interval, because those solvers can act on
    // it. What this function *does* fix is reading the literal at all:
    // strtod handles "inf" and scientific notation, and a value that cannot
    // be read is reported instead of silently becoming 0.
    double literal_to_double(const std::string& text) {
      const char* s = text.c_str();
      char* end = nullptr;
      const double v = std::strtod(s, &end);
      if (end == s || *end != '\0') {
        std::cerr << "Cannot read vnnlib numeric literal '" << text << "'." << std::endl;
        error = true;
        return 0.0;
      }
      // Gurobi's own infinity sentinel; it treats anything >= 1e30 as
      // unbounded, and passing a raw IEEE inf is not valid input.
      if (std::isinf(v)) { return v > 0.0 ? GRB_INFINITY : -GRB_INFINITY; }
      return v;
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

    GRBVar& make_variable_decl(const SV& sv) {
      std::string name = std::any_cast<std::string>(sv[0]);
      return get_var(name);
    }

    GRBTempConstr make_bound(const SV& sv) {
      std::string binary_operator = std::any_cast<std::string>(sv[0]);
      std::string name = std::any_cast<std::string>(sv[1]);
      GRBTempConstr tcons;

      try{
        double value = std::any_cast<double>(sv[2]);
        const auto& x = get_var(name);
        if (binary_operator == "<=") {
          tcons = x <= value;
        }
        else {
          assert (binary_operator == ">=");
          tcons = x >= value;
        }
      } catch (const std::bad_any_cast&) {
        std::string name2 = std::any_cast<std::string>(sv[2]);
        const auto& x = get_var(name);
        const auto& x2 = get_var(name2);
        if (binary_operator == "<=") {
          tcons = x <= x2;
        }
        else {
          assert (binary_operator == ">=");
          tcons = x >= x2;
        }
      }
      return tcons;
    }

    std::vector<GRBTempConstr> make_constraint(const SV& sv) {
      std::string logic_operator = std::any_cast<std::string>(sv[0]); // AND
      std::vector<GRBTempConstr> tcons(sv.size()-1);
      for (size_t i = 1; i < sv.size(); ++i) {
        tcons[i-1] = f(sv[i]);
      }
      return tcons;
    }

    void make_assertion(const SV& sv) {
      if (sv.size() == 1) {
        model.addConstr(f(sv[0]));
      }
      else {
        std::string logic_operator = std::any_cast<std::string>(sv[0]); // OR
        std::vector<GRBVar> bvars(sv.size() - 1);
        for (int i = 1; i < sv.size(); ++i) {
          bvars[i-1] = model.addVar(0, 1, 0, GRB_BINARY);
          std::vector<GRBTempConstr> tcons = g(sv[i]);
          for (int j = 0; j < tcons.size(); ++j) {
            model.addGenConstrIndicator(bvars[i-1], 1, tcons[j]);
          }
        }

        GRBLinExpr total_violation = 0;
        for (int i = 0; i < sv.size()-1; ++i) {
          total_violation += bvars[i];
        }
        model.addConstr(total_violation >= 1, "find_counter_example");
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
      else { return LayerType::Unknown; }
    }

    bool setLayerSize(Layer& layer) {
      if (layer.type == LayerType::Sub) { layer.size = layer.sub_values.size(); }
      else if (layer.type == LayerType::Div) { layer.size = layer.div_values.size(); }
      else if (layer.type == LayerType::Constant) { return true; }
      else if (layer.type == LayerType::Flatten) { layer.size = layers[layer.source_layers[0]].size; }
      else if (layer.type == LayerType::MatMul) { layer.size = layer.weights[0].size(); }
      // An Add is either a bias broadcast (one variable operand plus a 1-D
      // bias initializer) or a residual/skip merge (two variable operands and
      // no initializer at all). Sizing it from `biases` only covers the first
      // case: a merge has an empty bias vector, so the layer would get size 0
      // — no neurons, no constraints, and, when it is the graph output, no
      // Y_i either, leaving the vnnlib property asserted over free variables
      // and every instance trivially "sat" (this is what the whole cersyve
      // benchmark hits: all 36 networks end in a two-branch Add). Take the
      // size from a variable source layer whenever there is one; every
      // operand of an elementwise Add has the same shape. z3.hpp already
      // sizes Add this way.
      else if (layer.type == LayerType::Add) {
        layer.size = layer.source_layers.empty() ? layer.biases.size() : layers[layer.source_layers[0]].size;
      }
      else if (layer.type == LayerType::Gemm) { layer.size = layer.weights[0].size(); }
      else if (layer.type == LayerType::Relu) { layer.size = layers[layer.source_layers[0]].size; }
      else { return false; }
      return true;
    }

    void make_neurons(Layer& layer, bool isOutputLayer) {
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
          //   model.addQConstr(get_var(circle_map[name].first) * get_var(circle_map[name].first) + get_var(circle_map[name].second) * get_var(circle_map[name].second) == 1);
          // }
      }
      return true;
    }

    bool make_sub_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.sub_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
            model.addConstr(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
            int dim = i / (layer.input_height * layer.input_width);
            model.addConstr(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]) - layer.sub_values[dim]);
          }
      }
      return true;
    }

    bool make_div_node(Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.div_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
            model.addConstr(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
            int dim = i / (layer.input_height * layer.input_width);
            model.addConstr(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]) / layer.div_values[dim]);
          }
      }
      return true;
    }

    bool make_flatten_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
        // create eq constraint
        model.addConstr(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]));
      }
      return true;
    }

    bool make_add_node(const Layer& layer) {
      assert(layer.source_layers.size() > 0);
      if(layer.source_layers.size() == 1) {
        // A one-operand Add must be the bias-broadcast form; without a bias
        // there is nothing to add, and indexing layer.biases below would run
        // off the end.
        if (layer.biases.size() < layer.size) {
          std::cerr << "Add layer " << layer.id << " has a single source but only "
                    << layer.biases.size() << " bias values for " << layer.size << " neurons." << std::endl;
          return false;
        }
        for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
          // x = x + bias
          model.addConstr(get_var(layer.neurons[i]) == get_var(layers[layer.source_layers[0]].neurons[i]) + layer.biases[i]);
        }
      }
      else {
        for(size_t i = 0; i < layer.size; ++i) {
          GRBVar& out = get_var(layer.neurons[i]);
          GRBLinExpr expr = 0;
          for(size_t sidx = 0; sidx < layer.source_layers.size(); ++sidx){
            expr += get_var(layers[layer.source_layers[sidx]].neurons[i]);
          }
          model.addConstr(expr == out);
        }
      }
      return true;
    }

    bool make_matmul_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
          GRBVar& out = get_var(layer.neurons[i]);
          GRBLinExpr expr = 0;
          for (size_t j = 0; j < src.size; ++j)
            expr += layer.weights[j][i] * get_var(src.neurons[j]);
          model.addConstr(expr == out);
      }
      return true;
    }

    bool make_gemm_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
          GRBVar& out = get_var(layer.neurons[i]);
          GRBLinExpr expr = 0;
          for (size_t j = 0; j < src.size; ++j)
            expr += layer.weights[j][i] * get_var(src.neurons[j]);
          model.addConstr(expr + layer.biases[i] == out);
      }
      return true;
    }

    bool make_constant_node(const Layer& layer) { return true; }

    bool make_relu_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
        GRBVar& out = get_var(layer.neurons[i]);
        GRBVar vars[] = {get_var(layers[layer.source_layers[0]].neurons[i])};
        model.addGenConstrMax(out, vars, 1, 0.0);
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