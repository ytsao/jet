// Copyright 2026 Yi-Nung Tsao

#include "ibex.hpp"
#include "gurobi.hpp"
// #include "scip.hpp" // compile error with IBEX, they use same object name.
#include "z3.hpp"
#include "utility.hpp"
#include <filesystem>

int main(int argc, char** argv) {
	if (argc != 3 && argc != 4) {
		jet::print_usage(argv[0]);
		return 1;
	}

	const std::string solver_arg = argv[1];
	const std::string input_path = argv[2];
	const std::string vnnlib_path = argv[2];
	const std::string onnx_path = argc == 4 ? argv[3] : "";
	std::filesystem::path p(vnnlib_path);
	const bool use_hc4 = (solver_arg == "ibex-hc4");
	const std::vector<std::string> supported_solvers = {"ibex-default", "ibex-hc4", "gurobi", "z3"};

	if (!use_hc4 && std::find(supported_solvers.begin(), supported_solvers.end(), solver_arg) == supported_solvers.end()) {
		std::cerr << "Error: solver must be [ibex-default, ibex-hc4, gurobi, z3], got '" << solver_arg << "'\n";
		jet::print_usage(argv[0]);
		return 1;
	}

	if (!onnx_path.empty()) {
		if (solver_arg == "ibex-default" || solver_arg == "ibex-hc4") {
			jet::IBEX ibex_verifier(vnnlib_path, onnx_path);
			const std::string instance_name = p.stem().string() + ".bch";
			if (ibex_verifier.execute()) {
				jet::fly(ibex_verifier, use_hc4, instance_name.c_str());
			}
		}
		else if (solver_arg == "gurobi") {
			jet::GUROBI gurobi_verifier(vnnlib_path, onnx_path);
			const std::string instance_name = p.stem().string() + ".lp";
			if (gurobi_verifier.execute()) {
				jet::fly(gurobi_verifier, instance_name.c_str());
			}
		}
		else if (solver_arg == "z3") {
			jet::Z3 z3_verifier(vnnlib_path, onnx_path);
			const std::string instance_name = p.stem().string() + ".smt2";
			if (z3_verifier.execute()) {
				jet::fly(z3_verifier, instance_name.c_str());
			}
		}
	}
	else {
		std::ifstream f(input_path);
		if (!f.good()) {
			std::cerr << "Error: cannot open file '" << input_path << "'\n";
			return 1;
		}
		try {
			ibex::System system(input_path.c_str());
			jet::fly(system, use_hc4, input_path.c_str());
		} catch (const ibex::SyntaxError&) {
			std::cerr << "Error: invalid syntax in '" << input_path << "'.\n"
			          << "Ibex expects .bch or .mbx format only (not FlatZinc .fzn).\n"
			          << "Use e.g. ../benchs/solver/polynom/Brown-05.bch\n";
			return 1;
		} catch (const std::exception& e) {
			std::cerr << "Error loading '" << input_path << "': " << e.what() << "\n";
			return 1;
		}
	}

	return 0;
}
