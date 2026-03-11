#ifndef UTILITY_HPP
#define UTILITY_HPP

#include "ibex.h"

#include <iostream>

namespace jet {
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
}
#endif // UTILITY_HPP