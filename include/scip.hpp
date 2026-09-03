// Copyright 2026 Yi-Nung Tsao
#ifndef SCIP_HPP
#define SCIP_HPP

#include <cassert>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <unordered_map>
#include <map>
#include <string>
#include <iostream>
#include <fstream>
#include <stdexcept>
#include <memory>

#include "onnx-1.15.0/onnx.proto3.pb.h"
#include <google/protobuf/message_lite.h>
#include "scip/scip.h"
#include "scip/scipdefplugins.h"
#include "peglib.h"

#include "network.hpp"

namespace jet {

// SCIP_CALL_THROW mirrors SCIP's own SCIP_CALL macro, but throws instead of
// silently returning a SCIP_RETCODE from every single call site (there is no
// C++ exception-safe SCIP_CALL variant in the public API).
#define SCIP_CALL_THROW(x)                                                   \
  do {                                                                       \
    SCIP_RETCODE _scip_retcode = (x);                                        \
    if (_scip_retcode != SCIP_OKAY) {                                        \
      throw std::runtime_error("SCIP error, retcode = " + std::to_string(_scip_retcode)); \
    }                                                                        \
  } while (0)

class SCIP_SOLVER {
  using SV = peg::SemanticValues;

  // A single linear bound as it comes out of the vnnlib grammar, e.g.
  // "X_0 <= 0.5" or "X_0 <= X_1". Kept unevaluated (not turned into a SCIP
  // constraint right away) so an OR-of-ANDs assertion can later wrap each
  // bound of each conjunct behind an indicator constraint — same role
  // GRBTempConstr plays in gurobi.hpp / z3::expr plays in z3.hpp.
  struct Bound {
    std::string name;
    bool is_leq; // true: <=, false: >=
    bool rhs_is_var;
    double rhs_value;
    std::string rhs_name;
  };
  using Conjunct = std::vector<Bound>;

  SCIP* scip;
  std::vector<Layer> layers;
  std::map<std::string, SCIP_VAR*> variable_map;
  std::vector<SCIP_CONS*> owned_cons;
  const std::string& vnnlib_directory;
  const std::string& onnx_model_directory;
  bool error;
  // Set once nparse() has finished encoding the ONNX graph, so get_var() can
  // tell "declare this neuron" from "the vnnlib mentions an unknown variable".
  bool network_built = false;

  // Big-M used to linearize ReLU (y = max(x, 0)) as a MIP. Every intermediate
  // neuron value appearing in these VNN-COMP benchmarks is well within this
  // range once input bounds are propagated; soundness of the *encoding*
  // itself (not just the floating-point arithmetic solving it) still
  // depends on M actually dominating |x| — same assumption any big-M ReLU
  // encoding makes (Gurobi's own addGenConstrMax() sidesteps this, but SCIP
  // has no native max-constraint over continuous vars in the open-source
  // build, only indicator/SOS/logic constraints).
  static constexpr double RELU_BIG_M = 1e7;

public:
  SCIP_SOLVER(const std::string& vnnlib_directory, const std::string& onnx_model_directory):
    vnnlib_directory(vnnlib_directory),
    onnx_model_directory(onnx_model_directory),
    error(false),
    scip(nullptr)
  {
    SCIP_CALL_THROW(SCIPcreate(&scip));
    SCIP_CALL_THROW(SCIPincludeDefaultPlugins(scip));
    // Solve the MIP over exact rational arithmetic end-to-end (LP relaxation,
    // branch-and-bound, and the final feasibility certificate) instead of
    // floating point, so a "sat"/"unsat" verdict can't be an artifact of FP
    // rounding in the simplex or in cutting planes. Every double literal we
    // feed in below (ONNX weights/biases, vnnlib bounds) is itself an exact
    // rational (the value of its bit pattern), so building the model with
    // plain `double` transfers no precision loss into the exact solve.
    SCIP_CALL_THROW(SCIPenableExactSolving(scip, TRUE));
    // SCIP_CALL_THROW( SCIPsetIntParam(scip, "presolving/maxrounds", 0));
    SCIP_CALL_THROW(SCIPcreateProbBasic(scip, "SCIP_Verify"));
    SCIP_CALL_THROW(SCIPsetObjsense(scip, SCIP_OBJSENSE_MINIMIZE));
  }

  ~SCIP_SOLVER() {
    for (auto& kv : variable_map) {
      SCIPreleaseVar(scip, &kv.second);
    }
    for (auto* cons : owned_cons) {
      SCIPreleaseCons(scip, &cons);
    }
    if (scip != nullptr) {
      SCIPfree(&scip);
    }
  }

  bool execute() {
    try {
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
    } catch (const std::exception& e) {
      std::cerr << "SCIP error during execute(): " << e.what() << std::endl;
      error = true;
      return false;
    }
  }

public:
  // Default args can't reference the non-static `scip` member (default
  // argument expressions have no implicit `this`), so the "unbounded" case
  // is spelled out as SCIP's own default infinity value (1e20, see
  // SCIPinfinity()'s default in scip/set.c) rather than calling SCIPinfinity(scip).
  static constexpr double JET_SCIP_DEFAULT_INFINITY = 1e20;

  SCIP_VAR* create_var(const std::string& name, SCIP_VARTYPE vartype = SCIP_VARTYPE_CONTINUOUS, double lb = -JET_SCIP_DEFAULT_INFINITY, double ub = JET_SCIP_DEFAULT_INFINITY) {
    auto it = variable_map.find(name);
    if (it != variable_map.end()) {
      return it->second;
    }
    SCIP_VAR* var = nullptr;
    SCIP_CALL_THROW(SCIPcreateVarBasic(scip, &var, name.c_str(), lb, ub, 0.0, vartype));
    // Exact solving mode requires every variable to carry exact (rational)
    // bound/objective data before it's added to the problem; passing NULL
    // for lb/ub/obj tells SCIP to derive them from the double values just
    // given above (the value of a double's own bit pattern is always an
    // exact rational, so this loses no precision for the ONNX weights /
    // vnnlib bounds we build the model from).
    SCIP_CALL_THROW(SCIPaddVarExactData(scip, var, nullptr, nullptr, nullptr));
    SCIP_CALL_THROW(SCIPaddVar(scip, var));
    variable_map[name] = var;
    return var;
  }

  SCIP_VAR* get_var(const std::string& name) {
    auto it = variable_map.find(name);
    if (it == variable_map.end()) {
      // Once the network is encoded, every variable the vnnlib file can
      // legitimately mention (X_i, Y_i) already exists. Creating a missing
      // one on the fly gives it the default free range [-inf, +inf], which
      // makes the postcondition satisfiable by construction and silently
      // turns a hole in the ONNX encoding into a wrong "sat" verdict — so
      // flag it instead and let pparse() fail the instance (jet.cpp skips
      // solve() when execute() returns false).
      if (network_built) {
        std::cerr << "Variable '" << name << "' is used by the vnnlib file but was never created by the ONNX encoding." << std::endl;
        error = true;
      }
      return create_var(name);
    }
    return it->second;
  }

  SCIP_VAR* create_bin_var(const std::string& name) {
    return create_var(name, SCIP_VARTYPE_BINARY, 0.0, 1.0);
  }

  // RAII around a SCIP_RATIONAL* — exact solving mode's constraint handler
  // (cons_exactlinear) takes coefficients/sides as SCIP_RATIONAL rather than
  // plain `double`; every double we hand it (see SCIPrationalSetReal below)
  // is set to the exact value of that double's own bit pattern, so no
  // precision is lost converting the ONNX weights/vnnlib bounds we build the
  // model from.
  struct RationalGuard {
    SCIP_RATIONAL* r = nullptr;
    RationalGuard() { SCIP_CALL_THROW(SCIPrationalCreate(&r)); }
    ~RationalGuard() { if (r) SCIPrationalFree(&r); }
    RationalGuard(const RationalGuard&) = delete;
  };

  // sum(coeffs[i] * vars[i]) in [lhs, rhs]. lhs/rhs may be +-infinity
  // (SCIP_DEFAULT_INFINITY / -SCIP_DEFAULT_INFINITY, see create_var above).
  void add_linear(const std::string& name, const std::vector<SCIP_VAR*>& vars, const std::vector<double>& coeffs, double lhs, double rhs) {
    std::vector<std::unique_ptr<RationalGuard>> val_guards(vars.size());
    std::vector<SCIP_RATIONAL*> vals(vars.size());
    for (size_t i = 0; i < vars.size(); ++i) {
      val_guards[i] = std::make_unique<RationalGuard>();
      SCIPrationalSetReal(val_guards[i]->r, coeffs[i]);
      vals[i] = val_guards[i]->r;
    }
    RationalGuard lhs_r, rhs_r;
    if (lhs <= -JET_SCIP_DEFAULT_INFINITY) { SCIPrationalSetNegInfinity(lhs_r.r); } else { SCIPrationalSetReal(lhs_r.r, lhs); }
    if (rhs >= JET_SCIP_DEFAULT_INFINITY) { SCIPrationalSetInfinity(rhs_r.r); } else { SCIPrationalSetReal(rhs_r.r, rhs); }

    SCIP_CONS* cons = nullptr;
    SCIP_CALL_THROW(SCIPcreateConsBasicExactLinear(scip, &cons, name.c_str(), static_cast<int>(vars.size()),
                                                    const_cast<SCIP_VAR**>(vars.data()), vals.data(), lhs_r.r, rhs_r.r));
    SCIP_CALL_THROW(SCIPaddCons(scip, cons));
    owned_cons.push_back(cons);
  }

  void add_eq(const std::string& name, const std::vector<SCIP_VAR*>& vars, const std::vector<double>& coeffs, double value) {
    add_linear(name, vars, coeffs, value, value);
  }

  // binvar == 1  =>  sum(coeffs[i] * vars[i]) <= rhs, encoded as a big-M
  // linear constraint (cons_exactlinear only, not cons_indicator, since the
  // indicator constraint handler has no exact-mode counterpart in this SCIP
  // build): sum(coeffs*vars) + M*binvar <= rhs + M. Sound as long as M
  // dominates the LHS range whenever binvar == 0, same assumption
  // RELU_BIG_M relies on for the ReLU encoding below.
  void add_indicator_leq(const std::string& name, SCIP_VAR* binvar, const std::vector<SCIP_VAR*>& vars, const std::vector<double>& coeffs, double rhs) {
    std::vector<SCIP_VAR*> all_vars = vars;
    std::vector<double> all_coeffs = coeffs;
    all_vars.push_back(binvar);
    all_coeffs.push_back(RELU_BIG_M);
    add_linear(name, all_vars, all_coeffs, -JET_SCIP_DEFAULT_INFINITY, rhs + RELU_BIG_M);
  }

  void write(const char* filename) {
    SCIP_CALL_THROW(SCIPwriteOrigProblem(scip, filename, nullptr, FALSE));
  }

  bool solve(const double timeout, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& result_csv) {
    std::string result = "unknown";
    std::string runtime = "0";

    try {
      SCIP_CALL_THROW(SCIPsetRealParam(scip, "limits/time", timeout));
      SCIP_CALL_THROW(SCIPsolve(scip));
      runtime = std::to_string(SCIPgetSolvingTime(scip));

      SCIP_STATUS status = SCIPgetStatus(scip);
      // Same convention as gurobi.hpp/z3.hpp: the property is encoded as
      // "find a counter-example" (see make_assertion below), so a feasible
      // (optimal, since the objective is trivially 0) solution means the
      // property is violated -> "sat", and infeasibility means the property
      // holds -> "unsat".
      if (status == SCIP_STATUS_OPTIMAL) { result = "sat"; }
      else if (status == SCIP_STATUS_INFEASIBLE) { result = "unsat"; }
      else if (status == SCIP_STATUS_TIMELIMIT) { result = "timeout"; }
      else { result = "unknown"; }
      std::cout << "SCIP status: " << static_cast<int>(status) << std::endl;
    } catch (const std::exception& e) {
      std::cerr << "SCIP error during solve(): " << e.what() << std::endl;
      result = "unknown";
    }

    result_csv << onnx_path << "," << vnnlib_path << "," << result << "," << runtime << std::endl;
    return result == "sat" ? true : false;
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

        std::unordered_map<std::string, onnx::TensorProto> tensor_map;
        for (const auto& initializer : graph.initializer()) {
            tensor_map[initializer.name()] = initializer;
        }

        const onnx::ValueInfoProto& graph_input = graph.input(0);
        const auto& input_shape = graph_input.type().tensor_type().shape();
        size_t batch_size = input_shape.dim(0).dim_value() != 0 ? input_shape.dim(0).dim_value() : 1;
        size_t input_channels = input_shape.dim().size() > 1 ? input_shape.dim(1).dim_value() : 1;
        size_t input_height = input_shape.dim().size() > 2 ? input_shape.dim(2).dim_value() : 1;
        size_t input_width = input_shape.dim().size() > 3 ? input_shape.dim(3).dim_value() : 1;
        size_t input_dimensions = batch_size * input_channels * input_height * input_width;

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

        std::unordered_map<std::string, size_t> layer_index_map;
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
                        layer.weights = extract2DTensorData(tensor, layer.transB);
                        if (layer.type == LayerType::MatMul && i == 0) {
                            layer.matmul_weight_first = true;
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
            for (const auto& output_name : node.output()) {
                std::cout << "  Output: " << output_name << std::endl;
            }
#endif

            setLayerSize(layer);
            make_neurons(layer, graph.output()[0].name() == node.output()[0].c_str());
            layers.push_back(layer);
        }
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
    static Bound f(const std::any& any) {
      return std::any_cast<Bound>(any);
    }

    static Conjunct g(const std::any& any) {
      return std::any_cast<Conjunct>(any);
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

    SCIP_VAR* make_variable_decl(const SV& sv) {
      std::string name = std::any_cast<std::string>(sv[0]);
      return get_var(name);
    }

    Bound make_bound(const SV& sv) {
      std::string binary_operator = std::any_cast<std::string>(sv[0]);
      std::string name = std::any_cast<std::string>(sv[1]);
      Bound b;
      b.name = name;
      b.is_leq = (binary_operator == "<=");
      get_var(name);

      try {
        double value = std::any_cast<double>(sv[2]);
        b.rhs_is_var = false;
        b.rhs_value = value;
      } catch (const std::bad_any_cast&) {
        std::string name2 = std::any_cast<std::string>(sv[2]);
        get_var(name2);
        b.rhs_is_var = true;
        b.rhs_name = name2;
      }
      return b;
    }

    Conjunct make_constraint(const SV& sv) {
      Conjunct bounds(sv.size() - 1);
      for (size_t i = 1; i < sv.size(); ++i) {
        bounds[i - 1] = f(sv[i]);
      }
      return bounds;
    }

    // Turns a single Bound into the (vars, coeffs, rhs) triple for
    // sum(coeffs*vars) <= rhs, e.g. "X_0 <= 0.5" -> ({X_0}, {1}, 0.5) and
    // "X_0 >= X_1" -> ({X_0, X_1}, {-1, 1}, 0.0).
    void linearize_leq(const Bound& b, std::vector<SCIP_VAR*>& vars, std::vector<double>& coeffs, double& rhs) {
      SCIP_VAR* x = get_var(b.name);
      if (!b.rhs_is_var) {
        vars = { x };
        coeffs = { b.is_leq ? 1.0 : -1.0 };
        rhs = b.is_leq ? b.rhs_value : -b.rhs_value;
      }
      else {
        SCIP_VAR* x2 = get_var(b.rhs_name);
        if (b.is_leq) {
          // x <= x2  <=>  x - x2 <= 0
          vars = { x, x2 };
          coeffs = { 1.0, -1.0 };
        }
        else {
          // x >= x2  <=>  x2 - x <= 0
          vars = { x2, x };
          coeffs = { 1.0, -1.0 };
        }
        rhs = 0.0;
      }
    }

    void make_assertion(const SV& sv) {
      static int assertion_count = 0;
      ++assertion_count;
      if (sv.size() == 1) {
        Bound b = f(sv[0]);
        std::vector<SCIP_VAR*> vars;
        std::vector<double> coeffs;
        double rhs;
        linearize_leq(b, vars, coeffs, rhs);
        add_linear("assert_" + std::to_string(assertion_count), vars, coeffs, -SCIPinfinity(scip), rhs);
      }
      else {
        std::string logic_operator = std::any_cast<std::string>(sv[0]); // OR
        std::vector<SCIP_VAR*> bvars(sv.size() - 1);
        for (size_t i = 1; i < sv.size(); ++i) {
          std::string bname = "b_assert_" + std::to_string(assertion_count) + "_" + std::to_string(i);
          bvars[i - 1] = create_bin_var(bname);
          Conjunct conj = g(sv[i]);
          for (size_t j = 0; j < conj.size(); ++j) {
            std::vector<SCIP_VAR*> vars;
            std::vector<double> coeffs;
            double rhs;
            linearize_leq(conj[j], vars, coeffs, rhs);
            add_indicator_leq("ind_" + bname + "_" + std::to_string(j), bvars[i - 1], vars, coeffs, rhs);
          }
        }

        std::vector<double> ones(bvars.size(), 1.0);
        add_linear("find_counter_example_" + std::to_string(assertion_count), bvars, ones, 1.0, SCIPinfinity(scip));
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
      // MatMul is a generic op with no fixed operand order (unlike Gemm,
      // whose A/B roles are fixed by the ONNX spec): when the weight
      // initializer is the first operand (W @ X, e.g. nnet2onnx exports),
      // its native [row][col] layout is [output][input], so the output
      // dimension is the row count (weights.size()); when it's the second
      // operand (X @ W, e.g. the VNN-COMP acasxu-style exports), the layout
      // is [input][output], so the output dimension is the column count
      // (weights[0].size()) instead. See matmul_weight_first in
      // network.hpp. For a square weight matrix the two are
      // indistinguishable, which is how the weight-first case going wrong
      // went unnoticed until a non-square nnet2onnx export exposed it.
      else if (layer.type == LayerType::MatMul) {
        layer.size = layer.matmul_weight_first ? layer.weights.size() : layer.weights[0].size();
      }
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
      if (isOutputLayer) {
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
      for (size_t i = 0; i < input_layer.size; ++i) {
          std::string name = "X_" + std::to_string(i);
          create_var(name);
          input_layer.neurons.push_back(name);
      }
      return true;
    }

    bool make_sub_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      if (layer.sub_values.size() == 0) {
          for (size_t i = 0; i < layer.size; ++i) {
            add_eq("sub_eq_" + layer.neurons[i], { get_var(layer.neurons[i]), get_var(src.neurons[i]) }, { 1.0, -1.0 }, 0.0);
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
            int dim = i / (layer.input_height * layer.input_width);
            // y = x - c  <=>  y - x = -c
            add_eq("sub_" + layer.neurons[i], { get_var(layer.neurons[i]), get_var(src.neurons[i]) }, { 1.0, -1.0 }, -layer.sub_values[dim]);
          }
      }
      return true;
    }

    bool make_div_node(Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      if (layer.div_values.size() == 0) {
          for (size_t i = 0; i < layer.size; ++i) {
            add_eq("div_eq_" + layer.neurons[i], { get_var(layer.neurons[i]), get_var(src.neurons[i]) }, { 1.0, -1.0 }, 0.0);
          }
      }
      else {
          for (size_t i = 0; i < layer.size; ++i) {
            int dim = i / (layer.input_height * layer.input_width);
            // y = x / c  <=>  c*y - x = 0
            add_eq("div_" + layer.neurons[i], { get_var(layer.neurons[i]), get_var(src.neurons[i]) }, { layer.div_values[dim], -1.0 }, 0.0);
          }
      }
      return true;
    }

    bool make_flatten_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
        add_eq("flatten_" + layer.neurons[i], { get_var(layer.neurons[i]), get_var(src.neurons[i]) }, { 1.0, -1.0 }, 0.0);
      }
      return true;
    }

    bool make_add_node(const Layer& layer) {
      assert(layer.source_layers.size() > 0);
      if (layer.source_layers.size() == 1) {
        const auto& src = layers[layer.source_layers[0]];
        // A one-operand Add must be the bias-broadcast form; without a bias
        // there is nothing to add, and indexing layer.biases below would run
        // off the end.
        if (layer.biases.size() < layer.size) {
          std::cerr << "Add layer " << layer.id << " has a single source but only "
                    << layer.biases.size() << " bias values for " << layer.size << " neurons." << std::endl;
          return false;
        }
        for (size_t i = 0; i < layer.size; ++i) {
          // out = src + bias  <=>  out - src = bias
          add_eq("add_" + layer.neurons[i], { get_var(layer.neurons[i]), get_var(src.neurons[i]) }, { 1.0, -1.0 }, layer.biases[i]);
        }
      }
      else {
        for (size_t i = 0; i < layer.size; ++i) {
          std::vector<SCIP_VAR*> vars = { get_var(layer.neurons[i]) };
          std::vector<double> coeffs = { 1.0 };
          for (size_t sidx = 0; sidx < layer.source_layers.size(); ++sidx) {
            vars.push_back(get_var(layers[layer.source_layers[sidx]].neurons[i]));
            coeffs.push_back(-1.0);
          }
          add_eq("add_multi_" + layer.neurons[i], vars, coeffs, 0.0);
        }
      }
      return true;
    }

    bool make_matmul_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
          std::vector<SCIP_VAR*> vars = { get_var(layer.neurons[i]) };
          std::vector<double> coeffs = { 1.0 };
          for (size_t j = 0; j < src.size; ++j) {
            vars.push_back(get_var(src.neurons[j]));
            // i is the output index, j the input index. weights is
            // [output][input] when the weight was MatMul's first operand
            // (matmul_weight_first, so weights[i][j]) but [input][output]
            // when it was the second (weights[j][i]) — see setLayerSize
            // above and matmul_weight_first in network.hpp.
            coeffs.push_back(-(layer.matmul_weight_first ? layer.weights[i][j] : layer.weights[j][i]));
          }
          add_eq("matmul_" + layer.neurons[i], vars, coeffs, 0.0);
      }
      return true;
    }

    bool make_gemm_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      for (size_t i = 0; i < layer.size; ++i) {
          std::vector<SCIP_VAR*> vars = { get_var(layer.neurons[i]) };
          std::vector<double> coeffs = { 1.0 };
          for (size_t j = 0; j < src.size; ++j) {
            vars.push_back(get_var(src.neurons[j]));
            coeffs.push_back(-layer.weights[j][i]);
          }
          add_eq("gemm_" + layer.neurons[i], vars, coeffs, layer.biases[i]);
      }
      return true;
    }

    bool make_constant_node(const Layer& layer) { return true; }

    bool make_relu_node(const Layer& layer) {
      assert(layer.source_layers.size() == 1);
      const auto& src = layers[layer.source_layers[0]];
      const double M = RELU_BIG_M;
      for (size_t i = 0; i < layer.size; ++i) {
        SCIP_VAR* y = get_var(layer.neurons[i]);
        SCIP_VAR* x = get_var(src.neurons[i]);
        SCIP_VAR* a = create_bin_var("relu_b_" + layer.neurons[i]);

        // y >= x  <=>  x - y <= 0
        add_linear("relu_ge_x_" + layer.neurons[i], { x, y }, { 1.0, -1.0 }, -SCIPinfinity(scip), 0.0);
        // y >= 0
        add_linear("relu_ge_0_" + layer.neurons[i], { y }, { -1.0 }, -SCIPinfinity(scip), 0.0);
        // y <= x + M*(1-a)  <=>  y - x + M*a <= M
        add_linear("relu_le_x_" + layer.neurons[i], { y, x, a }, { 1.0, -1.0, M }, -SCIPinfinity(scip), M);
        // y <= M*a  <=>  y - M*a <= 0
        add_linear("relu_le_Ma_" + layer.neurons[i], { y, a }, { 1.0, -M }, -SCIPinfinity(scip), 0.0);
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

  tensor2d extract2DTensorData(const onnx::TensorProto& tensor, const bool isTrans) {
    tensor1d flat_data = extract1DTensorData(tensor);

    size_t num_rows, num_cols;
    num_rows = tensor.dims(0);
    num_cols = tensor.dims(1);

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
};
} // namespace jet

#endif
