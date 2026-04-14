// Copyright 2026 Yi-Nung Tsao
#ifndef MODELLING_HPP
#define MODELLING_HPP

#include "network.hpp"

namespace jet {

enum class SolverType {
    IBEX, 
    Z3, 
    SCIP,
    GUROBI,
};

class Variable {
public: 
    double lb; 
    double ub;
    char var_type;
    std::string name;
};

class MakeNode {
public:
    virtual void make_neurons(Layer& layer, bool isOutputLayer);
    virtual bool make_input_node(Layer& input_layer);
    virtual bool make_sub_node(const Layer& layer);
    virtual bool make_div_node(Layer& layer);
    virtual bool make_flatten_node(const Layer& layer);
    virtual bool make_add_node(const Layer& layer);
    virtual bool make_matmul_node(const Layer& layer);
    virtual bool make_gemm_node(const Layer& layer);
    virtual bool make_conv_node(const Layer& layer);
    virtual bool make_constant_node(const Layer& layer);
    virtual bool make_relu_node(const Layer& layer);
    virtual bool make_maxpool_node(const Layer& layer);
    virtual bool make_dropout_node(const Layer& layer);
    virtual bool make_batch_normalization_node(const Layer& layer);

    virtual 


    virtual ~MakeNode() = default;
};
} // namespace jet

#endif