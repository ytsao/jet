// Copyright 2026 Yi-Nung Tsao

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>
#include "verifier.hpp"
#include <filesystem>
#include <chrono>

//#include "test_onnxruntime.hpp"

// The GPU solver of JET (-arch jet, -arch fbarebones) is the separate executable `jet_solver` (solver/),
// built from the JET code of Turbo; this executable runs the other solvers (Ibex, Z3, Gurobi, SCIP).

#ifdef JET_WITH_IBEX
bool bch_instance(const std::string& solver_arg, const std::string& category, const std::string& bch_path, const double timeout) {
	std::ifstream f(bch_path);
	if (!f.good()) {
		std::cerr << "Error: cannot open file '" << bch_path << "'\n";
		return 1;
	}

	const bool use_hc4 = (solver_arg == "ibex-hc4");
	try {
		ibex::System system(bch_path.c_str());
		jet::fly_bch(system, timeout, use_hc4);
	} catch (const ibex::SyntaxError&) {
		std::cerr << "Error: invalid syntax in '" << bch_path << "'.\n"
					<< "Ibex expects .bch or .mbx format only (not FlatZinc .fzn).\n"
					<< "Use e.g. ../benchs/solver/polynom/Brown-05.bch\n";
		return 1;
	} catch (const std::exception& e) {
		std::cerr << "Error loading '" << bch_path << "': " << e.what() << "\n";
		return 1;
	}

	return true;
}
#else
bool bch_instance(const std::string& solver_arg, const std::string& category, const std::string& bch_path, const double timeout) {
	std::cerr << "Error: .bch/.mbx instances require the Ibex backend, which this build doesn't support.\n"
	          << "Available solvers: [" << jet::available_solvers() << "]\n";
	return false;
}
#endif

bool single_instance(const std::string& solver_arg, const std::string& category, const std::string& onnx_path, const std::string& vnnlib_path, const double timeout, const std::string& safe_onnx = "", const std::string& safe_vnnlib = "", const std::vector<std::string>& extra_args = {}) {
	std::string onnx_name = safe_onnx == "" ? onnx_path : safe_onnx;
	std::string vnnlib_name = safe_vnnlib == "" ? vnnlib_path : safe_vnnlib;
	std::cout << "onnx_name : " << onnx_name << " vnnlib_name : " << vnnlib_name << std::endl;

	if (!onnx_path.empty()) {
		auto verifier = jet::make_verifier(solver_arg, vnnlib_path, onnx_path);
		if (!verifier) {
			std::cerr << "Error: solver must be one of [" << jet::available_solvers() << "], got '" << solver_arg << "'\n";
			jet::print_usage(solver_arg.c_str());
			return false;
		}
		if (verifier->execute()) {
			// Model files are only for debugging: every backend solves its
			// in-memory model. Set JET_DUMP_MODEL=1 to keep a copy in ./<solver>/.
			if (std::getenv("JET_DUMP_MODEL")) {
				std::filesystem::create_directories("./" + solver_arg);
				const std::string model_path = "./" + solver_arg + "/" + onnx_name + "_" + vnnlib_name + "." + verifier->file_extension();
				verifier->write_model(model_path);
				std::cout << "model written to " << model_path << std::endl;
			}
			verifier->solve(timeout, extra_args);
		}
	}
	// else {
	// 	/* This part is for bch files. We turn-off this part until we need it*/
	
	return true;
}

bool batch_instances(const std::string& solver_arg, const std::string& category, const std::string& csv_path) {
	const std::string dir_path = "../../vnn_bench/benchmarks/data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
	std::string onnx_path = "";
	std::string vnnlib_path = "";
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
		std::string safe_onnx = row[0];
		std::string safe_vnnlib = row[1];
		std::replace(safe_onnx.begin(), safe_onnx.end(), '/', '_');
		std::replace(safe_vnnlib.begin(), safe_vnnlib.end(), '/', '_');
		onnx_path = dir_path + row[0];
		vnnlib_path = dir_path + row[1];

		timeout = std::stod(row[2]);
		std::cout << "onnx_path: " << onnx_path << " vnnlib_path: " << vnnlib_path << " timeout: " << timeout << std::endl;

		if (!single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, safe_onnx, safe_vnnlib)) {
			return false;
		}
	}
	return true;
}

int main(int argc, char** argv) {
	if (argc < 3) {
		jet::print_usage(argv[0]);
		return 1;
	}

	const std::string solver_arg = argv[1];
	const std::string category = argv[2];
	const std::string csv_path = argv[3];
	const std::string bch_path = argv[3];
	const bool is_csv = argc == 4 ? true : false;
	std::string vnnlib_path = argc >= 5 ? argv[3] : "";
	std::string onnx_path = argc >= 5 ? argv[4] : "";
	const double timeout = argc >= 6 ? std::stod(argv[5]) : 999999;
	// Any args past the timeout are forwarded verbatim to the backend (Verifier::solve); the current
	// backends ignore them.
	const std::vector<std::string> extra_args(argv + (argc > 6 ? 6 : argc), argv + argc);
	// const std::string dir_path = "../../data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
	const std::string dir_path = "../vnn_bench/benchmarks/data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
	std::string safe_vnnlib = vnnlib_path;
	std::string safe_onnx = onnx_path;
	std::replace(safe_vnnlib.begin(), safe_vnnlib.end(), '/', '_');
	std::replace(safe_onnx.begin(), safe_onnx.end(), '/', '_');
	vnnlib_path = dir_path + vnnlib_path;
	onnx_path = dir_path + onnx_path;

	// Results go to stdout only; vnn_bench's postprocess_*.py scripts parse them from there.
	bool result = false;
	switch(argc) {
		case 3:
			result = bch_instance(solver_arg, category, bch_path, timeout);
			break;
		case 4: 
			result = batch_instances(solver_arg, category, csv_path);
			break;
		case 5:
			result = single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, safe_onnx, safe_vnnlib, extra_args);
			break;
		default: // argc == 6, or argc > 6 with extra config args forwarded to the backend
			result = single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, safe_onnx, safe_vnnlib, extra_args);
			break;
	}

	return 0;
}
