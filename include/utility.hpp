#ifndef UTILITY_HPP
#define UTILITY_HPP

#include <ibex_CtcFixPoint.h>
#include <ibex_CtcFwdBwd.h>
#include "ibex.h"

#include <fstream>
#include <iostream>
#include "parser.hpp"


namespace jet {

/** Write an Ibex system to a file. Uses Ibex's operator<<; output format depends on your Ibex build.
 *  If the result is valid Minibex/.bch syntax, it can be reloaded with ibex::System(path).
 *  Ibex does not provide an official "save to .bch" API; this is the standard way to persist a system. */
inline bool save_system_to_file(const ibex::System& system, const char* path) {
	std::ofstream f(path);
	if (!f.good()) return false;
	// f << system.minibex(true);
	f << system.minibex(false);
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

static void print_solutions(const ibex::System& system, const ibex::CovSolverData& data) {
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
}

static void fly(ibex::System& system, bool use_hc4, const char* label) {
    if (use_hc4) {
		ibex::CtcHC4 hc4(system);
		ibex::CtcFixPoint fp(hc4);
		ibex::LargestFirst bisection(system.nb_var, 1e-5);
		ibex::CellStack buffer;
		ibex::Vector eps_x_min(system.nb_var, 1e-5);
		ibex::Vector eps_x_max(system.nb_var, 1e-3);
		ibex::Solver solver(system, fp, bisection, buffer, eps_x_min, eps_x_max);
		solver.time_limit = 300;
		std::cout << "ibex HC4 solving " << label << " ..." << std::endl;
		ibex::IntervalVector init_box = system.box;
		std::cout << "init_box: " << init_box << std::endl;
		hc4.contract(init_box);
		std::cout << "after hc4 contract, init_box: " << init_box << std::endl;
		solver.solve(init_box);
		solver.report();
		jet::print_solutions(system, solver.get_data());
	} else {
		ibex::DefaultSolver dsolver(system);
		dsolver.time_limit = 300;
		std::cout << "ibex default solver solving " << label << " ..." << std::endl;
		dsolver.solve(system.box);
		dsolver.report();
		jet::print_solutions(system, dsolver.get_data());
	}
}

static void fly(jet::Parser& parser, const bool use_hc4, const char* label) {
	if (use_hc4) {
		ibex::System& sys = parser.get_system();
		ibex::CtcHC4 hc4(sys);
		ibex::CtcFixPoint fp(hc4);
		ibex::LargestFirst bisection(sys.nb_var, 1e-5);
		ibex::CellStack buffer;
		ibex::Vector eps_x_min(sys.nb_var, 1e-5);
		ibex::Vector eps_x_max(sys.nb_var, 1e-3);
		ibex::Solver solver(sys, fp, bisection, buffer, eps_x_min, eps_x_max);
		solver.time_limit = 300;
		std::cout << "ibex HC4 solving " << label << " ..." << std::endl;
		ibex::IntervalVector init_box = sys.box;
		std::cout << "init_box: " << init_box << std::endl;
		hc4.contract(init_box);
		std::cout << "after hc4 contract, init_box: " << init_box << std::endl;
		solver.solve(init_box);
		solver.report();
		jet::print_solutions(sys, solver.get_data());
	}
	else {
		ibex::DefaultSolver dsolver(parser.get_system());
		dsolver.time_limit = 300;
		std::cout << "ibex default solver solving " << label << " ..." << std::endl;
		dsolver.solve(parser.get_system().box);
		dsolver.report();
		jet::print_solutions(parser.get_system(), dsolver.get_data());
	}
}

} // namespace jet
#endif // UTILITY_HPP