// Copyright 2026 Yi-Nung Tsao
#ifndef MODEL_HPP
#define MODEL_HPP

#include "ibex.h"
#include <memory>
#include <unordered_map>

namespace jet {

class Model {
    ibex::SystemFactory factory;
    ibex::System* system;
    ibex::CtcCompo* statements;

    // Store Variables by pointer so get_var() returns the same symbol as add_var();
    // otherwise copies get new ExprSymbols (e.g. symbol_x_0) and ExprCopy fails.
    std::map<std::string, ibex::Variable> variable_map;
public:
    Model() : system(nullptr), statements(nullptr) {}
    ~Model() {
        delete system;
        delete statements;
    }

    void set_statements(const ibex::CtcCompo& statements) {
        std::cout << "statements size: " << std::endl;
        this->statements = new ibex::CtcCompo(statements);
    }

    ibex::CtcCompo& get_statements() {
        return *statements;
    }

    const ibex::CtcCompo& get_statements() const {
        return *statements;
    }

    ibex::System& get_system() {
        if (system == nullptr) create_system();
        return *system;
    }

    const ibex::System& get_system() const {
        assert(system != nullptr);
        return *system;
    }

    void create_var(const std::string& name) {
        if (variable_map.find(name) != variable_map.end()) {
            return;
        }
        variable_map[name.c_str()] = ibex::Variable(name.c_str());
        factory.add_var(variable_map[name.c_str()]);
    }

    ibex::Variable& get_var(const std::string& name) {
        if (variable_map.find(name) == variable_map.end()) {
            create_var(name);
        }
        return variable_map[name];
    }

    void create_ctr(const ibex::NumConstraint& ctr) {
        factory.add_ctr(ctr);
    }

    void create_eq_constraint(const ibex::Variable& x, const ibex::ExprNode& y) {
        factory.add_ctr_eq(x - y);  // x == (expression)  <=>  (x - expr) = 0
    }

    void create_leq_constraint(const ibex::Variable& x, const ibex::ExprNode& y) {
        factory.add_ctr(x - y <= 0);  // x <= y
    }

    void create_geq_constraint(const ibex::Variable& x, const ibex::ExprNode& y) {
        factory.add_ctr(x - y >= 0);  // x >= y
    }

    // Max in constraints: use ibex::max(expr1, expr2) which returns an ExprNode.
    // Example: max(x, 0) = z   =>  add_ctr_eq(ibex::max(x, 0) - z)
    // Example: max(x, 0) <= z  =>  add_ctr(ibex::max(x, 0) - z <= 0)
    void create_relu_eq(const ibex::Variable& x, const ibex::Variable& z) {
        factory.add_ctr_eq(ibex::max(z, ibex::Interval(0.0)) - x);  // max(z, 0) = x
    }

    void create_system() { 
        system = new ibex::System(factory);
    }
};
}

#endif // MODEL_HPP