// Copyright 2026 Yi-Nung Tsao
#ifndef MODEL_HPP
#define MODEL_HPP

#include "ibex.h"

namespace jet {

class Model {
    ibex::SystemFactory factory;
    ibex::System* system;
public:
    Model() : system(nullptr) {}
    ~Model() {
        delete system;
    }

    bool create_var(const ibex::Variable& x) {
        factory.add_var(x);
        return true;
    }

    bool create_var(const std::string& name) {
        factory.add_var(ibex::Variable(name.c_str()));
        return true;
    }

    bool create_eq_constraint(const ibex::Variable& x, const ibex::Variable& y) {
        factory.add_ctr_eq(x - y);  // x == y  <=>  (x - y) = 0
        return true;
    }

    bool create_le_constraint(const ibex::Variable& x, const ibex::Variable& y) {
        factory.add_ctr((x - y) <= 0);  // x <= y
        return true;
    }

    bool create_ge_constraint(const ibex::Variable& x, const ibex::Variable& y) {
        factory.add_ctr((x - y) >= 0);  // x >= y
        return true;
    }

    // Ibex has no VariableVector; use either:
    // (1) Vector variable: Variable x(n); then x[0]+x[1]+...+x[n-1] = 0
    // (2) Array<const ExprSymbol>: add all vars, then build sum in a loop (below).

    /// Add variables from array and add constraint (sum(vars) + constant) = 0.
    /// Caller must ensure vars outlive the factory (e.g. keep Variables in scope until system is built).
    ///
    /// Example (x1 + x2 + x3 + x4 = 0):  add_vars_and_sum_eq_zero(arr);
    /// Example (x1 + x2 + x3 + x4 + 5.0 = 0):  add_vars_and_sum_eq_zero(arr, 5.0);
    /// Example (x1 + x2 - 3 = 0):  add_vars_and_sum_eq_zero(arr, -3.0);
    bool create_affine_eq(const ibex::Array<const ibex::ExprSymbol>& vars,
                                   double constant = 0.0) {
        if (vars.size() == 0 && constant == 0.0) return true;
        if (vars.size() == 0) {
            factory.add_ctr_eq(ibex::ExprConstant::new_scalar(ibex::Interval(constant)));
            return true;
        }
        factory.add_var(vars);
        const ibex::ExprNode* sum = &vars[0];
        for (int i = 1; i < vars.size(); ++i)
            sum = &((*sum) + vars[i]);
        if (constant != 0.0)
            sum = &((*sum) + constant);
        factory.add_ctr_eq(*sum);
        return true;
    }

    // Max in constraints: use ibex::max(expr1, expr2) which returns an ExprNode.
    // Example: max(x, 0) = z   =>  add_ctr_eq(ibex::max(x, 0) - z)
    // Example: max(x, 0) <= z  =>  add_ctr(ibex::max(x, 0) - z <= 0)
    bool create_relu_eq(const ibex::Variable& x, const ibex::Variable& z) {
        factory.add_ctr_eq(ibex::max(x, ibex::Interval(0.0)) - z);  // max(x, 0) = z
        return true;
    }

    bool create_system() { 
        system = new ibex::System(factory);
        return true;
    }
};
}

#endif // MODEL_HPP