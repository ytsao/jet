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
	const std::string csv_path = argv[2];
	const std::string category = argv[3];
	// const std::string input_path = argv[2]; // for bch files.

	// create a output csv file, its name is [solver_arg + category].csv
	std::ofstream results_csv(solver_arg + "_" + category + ".csv");
	if (!results_csv.is_open()) {
		std::cerr << "Error: cannot open file '" << solver_arg + "_" + category + ".csv' for writing\n";
		return 1;
	}
	results_csv << "onnx_path, vnnlib_path, result, time\n"; // create header

	const std::string dir_path = "/home/ytsao/code/research/vnncomp2025_benchmarks/benchmarks/sat_relu/";
	std::string vnnlib_path = "";
	std::string onnx_path = "";
	double timeout = 0.0;
	std::ifstream csv(csv_path);
	std::string line;
	if (!csv.is_open()) {
		std::cerr << "Error: cannot open file '" << csv_path << "'\n";
		return 1;
	}
	while (std::getline(csv, line)) {
		std::stringstream ss(line);
		std::string cell;
		std::vector<std::string> row;
		while (std::getline(ss, cell, ',')) {
			row.push_back(cell);
		}
		onnx_path = dir_path + row[0];
		vnnlib_path = dir_path + row[1];
		std::cout << "onnx_path: " << onnx_path << std::endl;
		std::cout << "vnnlib_path: " << vnnlib_path << std::endl;
		timeout = std::stod(row[2]);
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
				const std::string instance_name = "./" + solver_arg + "/" + p.stem().string() + ".bch";
				if (ibex_verifier.execute()) {
					jet::fly(ibex_verifier, timeout, use_hc4, instance_name.c_str(), onnx_path, vnnlib_path, results_csv);
				}
			}
			else if (solver_arg == "gurobi") {
				jet::GUROBI gurobi_verifier(vnnlib_path, onnx_path);
				const std::string instance_name = "./gurobi/" + p.stem().string() + ".lp";
				if (gurobi_verifier.execute()) {
					jet::fly(gurobi_verifier, timeout, instance_name.c_str(), onnx_path, vnnlib_path, results_csv);
				}
			}
			else if (solver_arg == "z3") {
				jet::Z3 z3_verifier(vnnlib_path, onnx_path);
				const std::string instance_name = "./z3/" + p.stem().string() + ".smt2";
				if (z3_verifier.execute()) {
					jet::fly(z3_verifier, timeout * 1000, instance_name.c_str(), onnx_path, vnnlib_path, results_csv);
				}
			}
		}
		// else {
		// 	/* This part is for bch files. We turn-off this part until we need it*/
		// 	std::ifstream f(input_path);
		// 	if (!f.good()) {
		// 		std::cerr << "Error: cannot open file '" << input_path << "'\n";
		// 		return 1;
		// 	}
		// 	try {
		// 		ibex::System system(input_path.c_str());
		// 		jet::fly(system, use_hc4, input_path.c_str());
		// 	} catch (const ibex::SyntaxError&) {
		// 		std::cerr << "Error: invalid syntax in '" << input_path << "'.\n"
		// 		          << "Ibex expects .bch or .mbx format only (not FlatZinc .fzn).\n"
		// 		          << "Use e.g. ../benchs/solver/polynom/Brown-05.bch\n";
		// 		return 1;
		// 	} catch (const std::exception& e) {
		// 		std::cerr << "Error loading '" << input_path << "': " << e.what() << "\n";
		// 		return 1;
		// 	}
		// }
	}





	return 0;
}
