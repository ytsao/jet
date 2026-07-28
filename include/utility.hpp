#ifndef UTILITY_HPP
#define UTILITY_HPP

#include <ibex_CtcFixPoint.h>
#include "ibex.h"

#include <fstream>
#include <iostream>
#include "ibex.hpp"


namespace jet {

/** Write an Ibex system to a file. Uses Ibex's operator<<; output format depends on your Ibex build.
 *  If the result is valid Minibex/.bch syntax, it can be reloaded with ibex::System(path).
 *  Ibex does not provide an official "save to .bch" API; this is the standard way to persist a system. */
inline bool save_system_to_file(const ibex::System& system, const char* path) {
	std::ofstream f(path);
	if (!f.good()) return false;
	f << system.minibex();
	return f.good();
}

inline void print_usage(const char* prog) {
	std::cerr << "Usage: " << prog << " <solver> <input.bch> [timeout_sec]\n"
	          << "  solver       'hc4' or 'default'\n"
	          << "  input        path to the input file (.bch or .mbx)\n"
              << "  vnnlib       path to the vnnlib file\n"
              << "  onnx         path to the onnx file\n"
	          << "Example 1: " << prog << " hc4 ../benchs/solver/polynom/Brown-05.bch\n"
              << "Example 2: " << prog << " hc4 ../benchs/solver/polynom/Brown-05.vnnlib ../benchs/solver/polynom/Brown-05.onnx\n";
}

static void print_solutions(const ibex::System& system, const ibex::CovSolverData& data, const std::string& bch_path, std::ofstream& results_csv) {
	if (data.nb_solution() == 0) {
		std::cout << "No solutions found." << std::endl;
	} else {
		for (int i = 0; i < data.nb_solution(); ++i) {
			std::cout << "--- Solution #" << i + 1 << " ---" << std::endl;
			const ibex::IntervalVector& sol_box = data.solution(i);
			for (int j = 0; j < system.nb_var; ++j) {
				std::cout << system.var_names()[j] << " = " << sol_box[j] << std::endl;
			}
		}
	}
	results_csv << bch_path << "," << bch_path << "," << data.nb_solution() << std::to_string(data.time()) << std::endl;
}

static void print_solutions(const ibex::System& system, const ibex::CovSolverData& data, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) {
	std::string result = "";
	std::string runtime = std::to_string(data.time());
	if (data.nb_solution() > 0) result = "sat";
	else if (data.nb_unknown() > 0) result = "unknown";
	else if (data.nb_pending() > 0) result = "timeout";
	else result = "unsat";
	std::cout << result << std::endl;
	results_csv << onnx_path << "," << vnnlib_path << "," << result << "," << runtime << std::endl;
}

static void fly(ibex::System& system, const double timeout, bool use_hc4, const std::string& bch_path, std::ofstream& results_csv){
	if (use_hc4) {
		ibex::CtcHC4 hc4(system);
		ibex::CtcFixPoint fp(hc4);
		ibex::LargestFirst bisection(system.nb_var, 1e-5);
		ibex::CellStack buffer;
		ibex::Vector eps_x_min(system.nb_var, 1e-7);
		ibex::Vector eps_x_max(system.nb_var, 1e-7);
		ibex::Solver solver(system, fp, bisection, buffer, eps_x_min, eps_x_max);
		solver.time_limit = timeout;
    	solver.boundary_test = solver.ALL_FALSE;
		ibex::IntervalVector init_box = system.box;
		hc4.contract(init_box);
		solver.solve(init_box);
		solver.report();
		jet::print_solutions(system, solver.get_data(), bch_path, results_csv);
	} else {
		ibex::DefaultSolver dsolver(system);
		dsolver.time_limit = timeout;
		dsolver.boundary_test = dsolver.ALL_FALSE;
		dsolver.time_limit = timeout;
		dsolver.solve(system.box);
		dsolver.report();
		jet::print_solutions(system, dsolver.get_data(), bch_path, results_csv);
	}
}

static void fly(ibex::System& system, const double timeout, bool use_hc4, const char* label, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) {
    if (use_hc4) {
		ibex::CtcHC4 hc4(system);
		ibex::CtcFixPoint fp(hc4);
		ibex::LargestFirst bisection(system.nb_var, 1e-5);
		ibex::CellStack buffer;
		ibex::Vector eps_x_min(system.nb_var, 1e-7);
		ibex::Vector eps_x_max(system.nb_var, 1e-7);
		ibex::Solver solver(system, fp, bisection, buffer, eps_x_min, eps_x_max);
		solver.time_limit = timeout;
    	solver.boundary_test = solver.ALL_FALSE;
		ibex::IntervalVector init_box = system.box;
		hc4.contract(init_box);
		solver.solve(init_box);
		solver.report();
		jet::print_solutions(system, solver.get_data(), onnx_path, vnnlib_path, results_csv);
	} else {
		ibex::DefaultSolver dsolver(system);
		dsolver.time_limit = timeout;
		dsolver.boundary_test = dsolver.ALL_FALSE;
		dsolver.time_limit = timeout;
		dsolver.solve(system.box);
		dsolver.report();
		jet::print_solutions(system, dsolver.get_data(), onnx_path, vnnlib_path, results_csv);
	}
}

static void fly(jet::IBEX& ibex_verifier, const double timeout, const bool use_hc4, const char* filename, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) {
	// Solve directly from the built system, bypassing the save/load roundtrip.
	// The roundtrip reloads via ibex::System(filename) which applies default
	// simplification level 1 and triggers "ExprNode: unknown expression id"
	// on the deep expression trees generated by neural network layers.
	fly(ibex_verifier.get_system(), timeout, use_hc4, filename, onnx_path, vnnlib_path, results_csv);
}

/*static void fly(jet::GUROBI& gurobi_verifier, const double timeout, const char* filename, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) {
	gurobi_verifier.write(filename);
	gurobi_verifier.solve(timeout, onnx_path, vnnlib_path, results_csv);
}*/

static void fly(jet::Z3& z3_verifier, const double timeout, const char* filename, const std::string& onnx_path, const std::string& vnnlib_path, std::ofstream& results_csv) {
	z3_verifier.write(filename);
	z3_verifier.solve(timeout, onnx_path, vnnlib_path, results_csv);
}

} // namespace jet
#endif // UTILITY_HPP
