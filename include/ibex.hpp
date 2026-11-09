// Copyright 2026 Yi-Nung Tsao
#ifndef IBEX_HPP
#define IBEX_HPP

#include <cassert>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <unordered_map>
#include <string>
#include <iostream>
#include <fstream>
#include <mutex>
#include <algorithm>

#include "onnx-1.15.0/onnx.proto3.pb.h"
#include <google/protobuf/message_lite.h>
#include <ibex_CtcCompo.h>
#include <ibex_CtcHC4.h>
#include <ibex_CtcUnion.h>
#include <ibex_NumConstraint.h>
#include <ibex_SystemFactory.h>

#include "peglib.h"

#include "network.hpp"
#include "onnx_cnn.hpp"

namespace jet {

// std::fesetround mutates the thread-wide FP rounding mode, which is shared
// process state on most platforms; serialize access so a concurrent call
// (e.g. from a parallel branch-and-bound search) cannot observe or clobber
// the rounding mode set here, which would silently break the soundness of
// the outward-rounded bounds produced below.
inline std::mutex& fenv_mutex() {
  static std::mutex m;
  return m;
}

inline ibex::Interval string_to_real(const std::string& s) {
  #if !defined(__GNUC__) && !defined(_MSC_VER)
    #pragma STDC FENV_ACCESS ON
  #endif
  std::lock_guard<std::mutex> lock(fenv_mutex());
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

class IBEX {
  using SV = peg::SemanticValues;

  ibex::SystemFactory factory;
  ibex::System* system;
  ibex::CtcCompo* statements;
  std::vector<Layer> layers;
  std::map<std::string, ibex::Variable*> variable_map;
  // Insertion order == the order variables were added to `factory`, which is
  // the order System later assigns global box indices in. NumConstraints
  // built with fewer arguments than the full system (e.g. one bound on a
  // single variable) get their local argument indices misinterpreted as
  // global system-variable indices by CtcFwdBwd/CtcHC4 (they don't remap —
  // see ibex_CtcFwdBwd.cpp), so any standalone constraint fed to a Ctc must
  // be declared over ALL system variables, in this order, to stay correct.
  std::vector<std::string> var_order_;
  std::vector<ibex::NumConstraint*> num_constraint_storage_;
  // CtcHC4 stores a reference to the constraint(s) it was built from, and
  // CtcUnion/CtcCompo store references to the Ctc objects passed to them
  // (see ibex_CtcHC4.h / ibex_CtcUnion.h / ibex_CtcCompo.h) — none of them
  // copy. Every contractor built from a temporary must therefore be kept
  // alive here for as long as anything may reference it.
  std::vector<ibex::Ctc*> ctc_storage_;
  const std::string& vnnlib_directory;
  const std::string& onnx_model_directory;
  bool error;
public:
  IBEX(const std::string& vnnlib_directory, const std::string& onnx_model_directory): vnnlib_directory(vnnlib_directory), onnx_model_directory(onnx_model_directory), error(false), system(nullptr), statements(nullptr) {
    // Disable expression simplification: IBEX's ExprSimplify cannot handle
    // deeply nested addition trees (e.g. dot products) and throws
    // "unknown expression id" during type dispatch on such expressions.
    factory.set_simplification_level(0);
  }
  ~IBEX() {
    for (auto* constraint : num_constraint_storage_) {
      delete constraint;
    }
    num_constraint_storage_.clear();
    for (auto* ctc : ctc_storage_) {
      delete ctc;
    }
    ctc_storage_.clear();
    for (auto& [name, var] : variable_map) {
      delete var;
    }
    variable_map.clear();
    delete statements;
    delete system;
  }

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
  void create_system() {
    std::cout << "[DEBUG] creating system from factory..." << std::flush;
    system = new ibex::System(factory);
    std::cout << " done (" << system->nb_var << " vars, " << system->nb_ctr << " ctrs)\n" << std::flush;
  }

  ibex::System& get_system() {
    assert(!error && "system may be incomplete: execute() reported a parse error");
    if (system == nullptr) create_system();
    return *system;
  }

  const ibex::System& get_system() const {
    assert(!error && "system may be incomplete: execute() reported a parse error");
    assert(system != nullptr);
    return *system;
  }

  void set_statements(const ibex::CtcCompo& statements) {
    this->statements = new ibex::CtcCompo(statements);
  }

  ibex::CtcCompo& get_statements() {
    return *statements;
  }

  const ibex::CtcCompo& get_statements() const {
    return *statements;
  }

  void create_var(const std::string& name) {
    if (variable_map.find(name) != variable_map.end()) {
      return;
    }
    // ibex::Variable is the intended abstraction for a variable shared
    // across many constraints/functions: each time it is converted to an
    // ExprSymbol it hands out a *fresh* symbol object (matched to the others
    // by name during system compilation). Ibex tags every ExprSymbol with
    // the Function that first uses it (see ibex_FunctionBuild.cpp), so
    // reusing the very same symbol object across two different constraints
    // throws "A symbol inside the expression of a function already belongs
    // to another function". We therefore store the Variable itself and
    // regenerate a symbol on every get_var() call rather than caching one.
    ibex::Variable* var = new ibex::Variable(name.c_str());
    variable_map[name] = var;
    var_order_.push_back(name);
    factory.add_var((const ibex::ExprSymbol&) *var);
  }

  // A fresh symbol for every system variable, in factory/System order. Use
  // this (not get_var()) whenever building a standalone NumConstraint that
  // will be handed to a Ctc rather than to factory.add_ctr(const ExprCtr&) —
  // see the var_order_ comment above for why.
  ibex::Array<const ibex::ExprSymbol> all_vars_expr() {
    std::vector<const ibex::ExprSymbol*> syms;
    syms.reserve(var_order_.size());
    for (const auto& name : var_order_) {
      syms.push_back(&get_var(name));
    }
    return ibex::Array<const ibex::ExprSymbol>(syms);
  }

  int var_index(const std::string& name) const {
    auto it = std::find(var_order_.begin(), var_order_.end(), name);
    assert(it != var_order_.end());
    return static_cast<int>(it - var_order_.begin());
  }

  const ibex::ExprSymbol& get_var(const std::string& name) {
    if (variable_map.find(name) == variable_map.end()) {
      create_var(name);
    }
    return (const ibex::ExprSymbol&) *variable_map[name];
  }

  void create_ctr(const ibex::NumConstraint& ctr) {
    factory.add_ctr(ctr);
  }

  void create_eq_constraint(const ibex::ExprSymbol& x, const ibex::ExprNode& y) {
    factory.add_ctr_eq(x - y);
  }

  void create_leq_constraint(const ibex::ExprSymbol& x, const ibex::ExprNode& y) {
    factory.add_ctr(x - y <= 0);
  }

  void create_geq_constraint(const ibex::ExprSymbol& x, const ibex::ExprNode& y) {
    factory.add_ctr(x - y >= 0);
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
      parser["Integer"] = [](const SV& sv) { return ibex::Interval(sv.token_to_number<double>()); };
      parser["Real"] = [](const SV& sv) { return string_to_real(sv.token_to_string()); };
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
        // partway through a file leaves behind a *partially built* system:
        // every constraint before the failure point is in it, and everything
        // after it is silently gone — usually including the output property,
        // which leaves nothing to refute and turns the run into a bogus
        // answer. Discard it instead of answering from it (jet.cpp skips
        // solve() when execute() returns false). Returning `true`
        // unconditionally also swallowed any error flagged while building the
        // constraints, so report that too.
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
        onnx::ModelProto model;

        if (!input.is_open()) {
            std::cerr << "Failed to open onnx file: " << onnx_model_directory << std::endl;
            error = true;
            return false;
        }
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

        std::cout << "input dimensions = " << input_dimensions << std::endl;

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
                        extractIntAttributes(node, layer);
                        extractFloatAttributes(node, layer);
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
      std::cout << "--------------------------------" << std::endl;
      std::cout << "sv = " << sv.token_to_string() << std::endl;
      std::cout << "--------------------------------" << std::endl;
      std::vector<ibex::CtcUnion*> ctc_vector;
      for (size_t i = 0; i < sv.size(); ++i) {
        try {
          ibex::CtcUnion* ctc = std::any_cast<ibex::CtcUnion*>(sv[i]);
          // ctc is already heap-allocated (by make_assertion); keep the
          // pointer itself instead of copying into a local-lifetime vector,
          // since Array<Ctc>/CtcCompo below only ever store a reference to it.
          ctc_storage_.push_back(ctc);
          ctc_vector.push_back(ctc);
        } catch (std::bad_any_cast) {
          continue;
        }
      }
      ibex::Array<ibex::Ctc> andCons(ctc_vector.size());
      for (size_t i = 0; i < ctc_vector.size(); ++i) {
        andCons.set_ref(i, *ctc_vector[i]);
      }
      set_statements(ibex::CtcCompo(andCons));
      return get_statements();
    }

    void make_variable_decl(const SV& sv) {
      std::string name = std::any_cast<std::string>(sv[0]);
      get_var(name); // ensure the variable is registered
    }

    ibex::NumConstraint* make_bound(const SV& sv) {
      std::string binary_operator = std::any_cast<std::string>(sv[0]);
      std::string name = std::any_cast<std::string>(sv[1]);
      ibex::NumConstraint* ctr = nullptr;

      // Build the constraint over ALL system variables (not just the one(s)
      // it actually mentions): CtcFwdBwd/CtcHC4 built from a bare
      // NumConstraint treat the constraint Function's *local* argument
      // indices as global system-box indices with no remapping, so a
      // constraint declared over fewer variables than the system silently
      // ends up contracting the wrong box component (see var_order_ above).
      ibex::Array<const ibex::ExprSymbol> all_vars = all_vars_expr();
      int idx = var_index(name);
      const ibex::ExprNode& x = all_vars[idx];

      try{
        ibex::Interval value = std::any_cast<ibex::Interval>(sv[2]);
        if (binary_operator == "<=") {
          ctr = new ibex::NumConstraint(all_vars, x <= value);
        }
        else {
          assert (binary_operator == ">=");
          ctr = new ibex::NumConstraint(all_vars, x >= value);
        }
      } catch (const std::bad_any_cast&) {
        std::string name2 = std::any_cast<std::string>(sv[2]);
        int idx2 = var_index(name2);
        const ibex::ExprNode& x2 = all_vars[idx2];
        if (binary_operator == "<=") {
          ctr = new ibex::NumConstraint(all_vars, x - x2 <= 0.0);
        }
        else {
          assert (binary_operator == ">=");
          ctr = new ibex::NumConstraint(all_vars, x - x2 >= 0.0);
        }
      }
      num_constraint_storage_.push_back(ctr);
      return ctr;
    }

    ibex::CtcCompo* make_constraint(const SV& sv) {
      // std::string logic_operator = std::any_cast<std::string>(sv[0]);
      // // Add eapendulum_finetune_conch bound/constraint to the Ibex system so get_system() reflects all constraints
      // for (size_t i = 1; i < sv.size(); ++i) {
      //   create_ctr(*g(sv[i]));
      // }
      ibex::Array<ibex::Ctc> hc4s(sv.size() - 1);
      for (size_t i = 1; i < sv.size(); ++i) {
        ibex::CtcHC4* hc4 = new ibex::CtcHC4(*(g(sv[i])));
        ctc_storage_.push_back(hc4);
        hc4s.set_ref(i - 1, *hc4);
      }

      return new ibex::CtcCompo(hc4s);
    }

    ibex::CtcUnion* make_assertion(const SV& sv) {
      if (sv.size() == 1) {
        ibex::NumConstraint& ctc = *g(sv[0]); // already heap-owned by num_constraint_storage_
        create_ctr(ctc);
        ibex::CtcHC4* hc4 = new ibex::CtcHC4(ctc);
        ctc_storage_.push_back(hc4);
        ibex::CtcUnion* andCons = new ibex::CtcUnion(*hc4);
        return andCons;
      }
      else {
        std::string logic_operator = std::any_cast<std::string>(sv[0]); // OR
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
      for (size_t i = 0; i < input_layer.size; ++i) {
          std::string name = "X_" + std::to_string(i);
          create_var(name);
          input_layer.neurons.push_back(name);
      }
      return true;
    }

    bool make_sub_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.sub_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
              create_eq_constraint(get_var(layer.neurons[i]), get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
              int dim = i / (layer.input_height * layer.input_width);
              create_eq_constraint(get_var(layer.neurons[i]), get_var(layers[layer.source_layers[0]].neurons[i]) - layer.sub_values[dim]);
          }
      }
      return true;
    }

    bool make_div_node(Layer& layer) {
      assert(layer.source_layers.size() == 1);
      if (layer.div_values.size() == 0) {
          // create eq constraint
          for (size_t i = 0; i < layer.size; ++i) {
              create_eq_constraint(get_var(layer.neurons[i]), get_var(layers[layer.source_layers[0]].neurons[i]));
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
              int dim = i / (layer.input_height * layer.input_width);
              create_eq_constraint(get_var(layer.neurons[i]), get_var(layers[layer.source_layers[0]].neurons[i]) / layer.div_values[dim]);
          }
      }
      return true;
    }

    bool make_flatten_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
          create_eq_constraint(get_var(layer.neurons[i]), get_var(layers[layer.source_layers[0]].neurons[i]));
      }
      return true;
    }

    bool make_add_node(const Layer& layer) {
      assert(layer.source_layers.size() > 0);
      if (layer.source_layers.size() == 1) {
        for(size_t i = 0; i < layer.size; ++i) {
          factory.add_ctr_eq(get_var(layer.neurons[i]) - (get_var(layers[layer.source_layers[0]].neurons[i]) + layer.biases[i]));
        }
      }
      else{
        for(size_t i = 0; i < layer.size; ++i){
          const ibex::ExprNode* acc = &(get_var(layers[layer.source_layers[0]].neurons[i]) + 0.0);
          for(size_t sidx = 1; sidx < layer.source_layers.size(); ++sidx) {
              acc = &(*acc + get_var(layers[layer.source_layers[sidx]].neurons[i]));
          }
          factory.add_ctr_eq(get_var(layer.neurons[i]) - *acc);
        }
      }
      return true;
    }

    bool make_matmul_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      
      std::vector<const ibex::ExprNode*> terms;
      for (size_t i = 0; i < layer.size; ++i) {
          // Heap-allocated ExprNode references (never copied by value), summed as a balanced tree (see
          // balanced_sum), with no term for a zero weight.
          terms.clear();
          for (size_t j = 0; j < src.size; ++j) {
              if (layer.weights[j][i] != 0.0f) { terms.push_back(&(get_var(src.neurons[j]) * layer.weights[j][i])); }
          }
          if (terms.empty()) { factory.add_ctr_eq(get_var(layer.neurons[i]) - ibex::ExprConstant::new_scalar(ibex::Interval(0.0))); }
          else { factory.add_ctr_eq(get_var(layer.neurons[i]) - balanced_sum(terms)); }
      }
      return true;
    }

    bool make_gemm_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      std::vector<const ibex::ExprNode*> terms;
      for (size_t i = 0; i < layer.size; ++i) {
          // As make_matmul_node, plus the bias: y_i = sum + b_i.
          terms.clear();
          for (size_t j = 0; j < src.size; ++j) {
              if (layer.weights[j][i] != 0.0f) { terms.push_back(&(get_var(src.neurons[j]) * layer.weights[j][i])); }
          }
          if (terms.empty()) { factory.add_ctr_eq(get_var(layer.neurons[i]) - ibex::ExprConstant::new_scalar(ibex::Interval(layer.biases[i]))); }
          else { factory.add_ctr_eq(get_var(layer.neurons[i]) - (balanced_sum(terms) + layer.biases[i])); }
      }
      return true;
    }

    // The sum of `terms` (not empty) as a balanced tree of additions, depth log2(n) instead of the n of a
    // chain acc = acc + t: Ibex walks expressions recursively, and a row can be long (1152 terms for a
    // 3x3 Conv over 128 channels, 61504 for the Gemm of malbeware). Consumes `terms`.
    static const ibex::ExprNode& balanced_sum(std::vector<const ibex::ExprNode*>& terms) {
      assert(!terms.empty());
      while (terms.size() > 1) {
        size_t n = 0;
        for (size_t t = 0; t + 1 < terms.size(); t += 2) { terms[n++] = &(*terms[t] + *terms[t + 1]); }
        if (terms.size() % 2 == 1) { terms[n++] = terms.back(); }
        terms.resize(n);
      }
      return *terms[0];
    }

    // Conv: one equation per output neuron, out == b_o + sum w * in over the kernel positions inside the
    // input (cnn::for_each_term), built on the fly from the flat kernel -- no lowered matrix and no zero
    // term, summed by balanced_sum. The source ibex::Variable are looked up once; each use still converts
    // to a fresh symbol, as get_var() does.
    bool make_conv_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      std::vector<ibex::Variable*> in(src.size);
      for (size_t s = 0; s < src.size; ++s) {
        get_var(src.neurons[s]);
        in[s] = variable_map[src.neurons[s]];
      }
      std::vector<const ibex::ExprNode*> terms;
      for (size_t j = 0; j < layer.size; ++j) {
        terms.clear();
        cnn::for_each_term(layer, j, [&](size_t s, size_t k) {
          terms.push_back(&((const ibex::ExprSymbol&) *in[s] * static_cast<double>(layer.conv_kernel[k])));
        });
        const double b = layer.biases[cnn::channel_of(layer, j)];
        if (terms.empty()) {
          factory.add_ctr_eq(get_var(layer.neurons[j]) - ibex::ExprConstant::new_scalar(ibex::Interval(b)));
          continue;
        }
        factory.add_ctr_eq(get_var(layer.neurons[j]) - (balanced_sum(terms) + b));
      }
      return true;
    }

    bool make_constant_node(const Layer& layer) { return true; }

    bool make_relu_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      for (size_t i = 0; i < layer.size; ++i) {
          // create eq constraint
        factory.add_ctr_eq(ibex::max(get_var(layers[layer.source_layers[0]].neurons[i]), ibex::Interval(0.0)) - get_var(layer.neurons[i]));
      }
      return true;
    }

    void extractIntAttributes(const onnx::NodeProto& node, Layer& layer) {
      for (const auto& attr : node.attribute()) {
        const std::string& attr_name = attr.name();

        if (attr_name == "transB") { layer.transB = attr.i(); }
        else if (attr_name == "transA") { layer.transA = attr.i(); }
        else if (attr_name == "group") { layer.group = attr.i(); }

        if (attr.ints_size() > 0) {
          if (attr_name == "dilations") { extractIntArrayAttributes(attr, layer.dilations); }
          else if (attr_name == "kernel_shape") { extractIntArrayAttributes(attr, layer.kernel_shape); }
          else if (attr_name == "pads") { extractIntArrayAttributes(attr, layer.pads); }
          else if (attr_name == "strides") { extractIntArrayAttributes(attr, layer.strides); }
        } 
      }

      return;
    }

    void extractIntArrayAttributes(const onnx::AttributeProto& attr, tensor1d& data) {
      size_t size = attr.ints_size();
      for(size_t i = 0; i < size; ++i) {
        data.push_back(attr.ints()[i]);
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
