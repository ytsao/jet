// Copyright 2026 Yi-Nung Tsao
#ifndef IBEX_HPP
#define IBEX_HPP

#include "ibex.h"
#include "modelling.hpp"
#include <any>

namespace jet {

class IBEXModel : public MakeNode {
private: 
    static ibex::ExprNode f(const std::any& any) {
        return std::any_cast<ibex::ExprNode>(any);
    }

    static ibex::NumConstraint* g(const std::any& any) {
        return std::any_cast<ibex::NumConstraint*>(any);
    }

public:
    void make_neurons(Layer& layer, bool isOutputLayer) override {

    }

    bool make_input_node(Layer& input_layer) override {

    }

    bool make_sub_node(const Layer& layer) override {

    }

    bool make_div_node(Layer& layer) override {

    }

    bool make_flatten_node(const Layer& layer) override {

    }

    bool make_add_node(Layer& layer) override {

    }

    bool make_matmul_node(Layer& layer) override {

    }

    bool make_gemm_node(Layer& layer) override {

    }

    bool make_conv_node(Layer& layer) override {

    }

    bool make_constant_node(Layer& layer) override {

    }

    bool make_relu_node(Layer& layer) override {

    }

    bool make_maxpool_node(Layer& layer) override {

    }

    bool make_dropout_node(Layer& layer) override {

    }

    bool make_batch_normalization_node(Layer& layer) override {

    }
};

} // namespace jet

#endif