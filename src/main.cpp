#include <ibex_DefaultSolver.h>
#include "ibex.h"
#include <iostream>
#include <memory>
#include <cstring>
#include <cstdlib>
#include <fstream>

static void print_usage(const char* prog) {
	std::cerr << "Usage: " << prog << " <input.bch> <solver> [timeout_sec]\n"
	          << "  input.bch    path to the IBEX system file (.bch or .mbx)\n"
	          << "  solver       'hc4' or 'default'\n"
	          << "  timeout_sec  optional: max time in seconds (default: no limit)\n"
	          << "Note: Ibex expects .bch/.mbx format, not FlatZinc (.fzn).\n"
	          << "Example: " << prog << " ../benchs/solver/polynom/Brown-05.bch hc4 60\n";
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

int main(int argc, char** argv) {
	if (argc != 3) {
		print_usage(argv[0]);
		return 1;
	}

	const char* input_path = argv[1];
	const char* solver_arg = argv[2];
	const bool use_hc4 = (std::strcmp(solver_arg, "hc4") == 0);
	const bool use_default = (std::strcmp(solver_arg, "default") == 0);

	if (!use_hc4 && !use_default) {
		std::cerr << "Error: solver must be 'hc4' or 'default', got '" << solver_arg << "'\n";
		print_usage(argv[0]);
		return 1;
	}

	// Check file exists
	std::ifstream f(input_path);
	if (!f.good()) {
		std::cerr << "Error: cannot open file '" << input_path << "'\n";
		return 1;
	}

	try {
		ibex::System system(input_path);
		if (use_hc4) {
		ibex::CtcHC4 hc4(system);
		ibex::LargestFirst bisection(system.nb_var, 1e-10);
		ibex::CellStack buffer;
		ibex::Vector eps_x_min(system.nb_var, 1e-10);
		ibex::Vector eps_x_max(system.nb_var, POS_INFINITY);
		ibex::Solver solver(system, hc4, bisection, buffer, eps_x_min, eps_x_max);
		solver.time_limit = 300;
		std::cout << "ibex HC4 solving " << input_path << " ..." << std::endl;
		solver.solve(system.box);
		solver.report();
		print_solutions(system, solver.get_data());
	} else {
		ibex::DefaultSolver dsolver(system);
		dsolver.time_limit = 300;
		std::cout << "ibex default solver solving " << input_path << " ..." << std::endl;
		dsolver.solve(system.box);
		dsolver.report();
		print_solutions(system, dsolver.get_data());
	}
	} catch (const ibex::SyntaxError&) {
		std::cerr << "Error: invalid syntax in '" << input_path << "'.\n"
		          << "Ibex expects .bch or .mbx format only (not FlatZinc .fzn).\n"
		          << "Use e.g. ../benchs/solver/polynom/Brown-05.bch\n";
		return 1;
	} catch (const std::exception& e) {
		std::cerr << "Error loading '" << input_path << "': " << e.what() << "\n";
		return 1;
	}

	

	return 0;
}