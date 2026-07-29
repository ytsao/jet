// Copyright 2026 Yi-Nung Tsao

// #include "scip.hpp" // compile error with IBEX, they use same object name.
#include "verifier.hpp"
#include <filesystem>
#include <chrono>

//#include "test_onnxruntime.hpp"

// cpu/fbarebones mirror turbo/src/turbo.cpp's own structure directly: build
// a Configuration via Turbo's own parse_args() (src/config.cpp, a dev copy
// of Turbo's) and dispatch straight to cpu_solve() /
// fbarebones::fbarebones_dive_and_solve() — no wrapper translation unit, no
// Verifier subclass, no stdout-capture trick.
#if defined(JET_WITH_CPU_SOLVER) || defined(JET_WITH_FBAREBONES)
#include "config.hpp"
#endif
#ifdef JET_WITH_CPU_SOLVER
#include "cpu_solving.hpp"
#endif
#ifdef JET_WITH_FBAREBONES
#include "fbarebones_dive_and_solve.hpp"
#endif

#if defined(JET_WITH_CPU_SOLVER) || defined(JET_WITH_FBAREBONES)
// cpu_solve()/fbarebones_dive_and_solve() print their own sat/unsat/unknown/
// timeout verdict directly (see common_solving.hpp) and return void — same
// as Turbo's own turbo.cpp, we don't capture/parse that back into the CSV
// row here, we just record that the run happened and how long it took.
bool run_turbo_backend(const std::string& solver_arg, const std::string& onnx_path, const std::string& vnnlib_path, double timeout, std::ofstream& results_csv, const std::vector<std::string>& extra_args) {
	using namespace battery;
	std::vector<std::string> argv_storage = {
		"jet", "-arch", solver_arg,
		"-vnnlib_path", vnnlib_path,
		"-onnx_path", onnx_path,
		"-t", std::to_string(static_cast<size_t>(timeout * 1000.0)),
	};
	argv_storage.insert(argv_storage.end(), extra_args.begin(), extra_args.end());
	std::vector<char*> argv_ptrs;
	argv_ptrs.reserve(argv_storage.size());
	for (auto& s : argv_storage) {
		argv_ptrs.push_back(s.data());
	}
	Configuration<standard_allocator> config = parse_args(static_cast<int>(argv_ptrs.size()), argv_ptrs.data());

	auto start = std::chrono::steady_clock::now();
#ifdef JET_WITH_CPU_SOLVER
	if (solver_arg == "cpu") { cpu_solve(config); }
#endif
#ifdef JET_WITH_FBAREBONES
	if (solver_arg == "fbarebones") { fbarebones::fbarebones_dive_and_solve(config); }
#endif
	auto end = std::chrono::steady_clock::now();
	double elapsed = std::chrono::duration<double>(end - start).count();

	results_csv << onnx_path << "," << vnnlib_path << ",see stdout," << elapsed << std::endl;
	return true;
}
#endif

#ifdef JET_WITH_IBEX
bool bch_instance(const std::string& solver_arg, const std::string& category, const std::string& bch_path, const double timeout, std::ofstream& results_csv) {
	std::ifstream f(bch_path);
	if (!f.good()) {
		std::cerr << "Error: cannot open file '" << bch_path << "'\n";
		return 1;
	}

	const bool use_hc4 = (solver_arg == "ibex-hc4");
	try {
		ibex::System system(bch_path.c_str());
		jet::fly(system, timeout, use_hc4, bch_path, results_csv);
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
bool bch_instance(const std::string& solver_arg, const std::string& category, const std::string& bch_path, const double timeout, std::ofstream& results_csv) {
	std::cerr << "Error: .bch/.mbx instances require the Ibex backend, which this build doesn't support.\n"
	          << "Available solvers: [" << jet::available_solvers() << "]\n";
	return false;
}
#endif

bool single_instance(const std::string& solver_arg, const std::string& category, const std::string& onnx_path, const std::string& vnnlib_path, const double timeout, std::ofstream& results_csv, const std::string& safe_onnx = "", const std::string& safe_vnnlib = "", const std::vector<std::string>& extra_args = {}) {
	std::string onnx_name = safe_onnx == "" ? onnx_path : safe_onnx;
	std::string vnnlib_name = safe_vnnlib == "" ? vnnlib_path : safe_vnnlib;
	std::cout << "onnx_name : " << onnx_name << " vnnlib_name : " << vnnlib_name << std::endl;

	if (!onnx_path.empty()) {
#ifdef JET_WITH_CPU_SOLVER
		if (solver_arg == "cpu") {
			return run_turbo_backend(solver_arg, onnx_path, vnnlib_path, timeout, results_csv, extra_args);
		}
#endif
#ifdef JET_WITH_FBAREBONES
		if (solver_arg == "fbarebones") {
			return run_turbo_backend(solver_arg, onnx_path, vnnlib_path, timeout, results_csv, extra_args);
		}
#endif
		auto verifier = jet::make_verifier(solver_arg, vnnlib_path, onnx_path);
		if (!verifier) {
			std::cerr << "Error: solver must be one of [" << jet::available_solvers() << "], got '" << solver_arg << "'\n";
			jet::print_usage(solver_arg.c_str());
			return false;
		}
		std::filesystem::create_directories("./" + solver_arg);
		const std::string instance_name = "./" + solver_arg + "/" + onnx_name + "_" + vnnlib_name + "." + verifier->file_extension();
		if (verifier->execute()) {
			verifier->solve(timeout, instance_name, onnx_path, vnnlib_path, results_csv, extra_args);
		}
		std::filesystem::remove(instance_name);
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
		
		std::ofstream result_csv(solver_arg + "_" + category + "_" + safe_onnx + "_" + safe_vnnlib + ".csv");
		if(!result_csv.is_open()){
			std::cerr << "Error: Cannot open file " << solver_arg + "_" + category + "_" + safe_onnx + "_" + safe_vnnlib + ".csv for writing\n";
			return false;
		}
		result_csv << "onnx_path, vnnlib_path, result, time\n";
		timeout = std::stod(row[2]);
		std::cout << "onnx_path: " << onnx_path << " vnnlib_path: " << vnnlib_path << " timeout: " << timeout << std::endl;

		if (!single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, result_csv, safe_onnx, safe_vnnlib)) {
			result_csv.close();
			return false;
		}
		result_csv.close();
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
	// Any args past the timeout are forwarded verbatim to backends that
	// support extra configuration (currently cpu/fbarebones, via Turbo's own
	// parse_args() — see config.cpp), e.g.:
	//   ./jet cpu sat_relu vnnlib/x.vnnlib onnx/x.onnx 100 -seed 42 -disable_simplify
	const std::vector<std::string> extra_args(argv + (argc > 6 ? 6 : argc), argv + argc);
	// const std::string dir_path = "../../data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
	const std::string dir_path = "../vnn_bench/benchmarks/data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
	std::string safe_vnnlib = vnnlib_path;
	std::string safe_onnx = onnx_path;
	std::replace(safe_vnnlib.begin(), safe_vnnlib.end(), '/', '_');
	std::replace(safe_onnx.begin(), safe_onnx.end(), '/', '_');
	vnnlib_path = dir_path + vnnlib_path;
	onnx_path = dir_path + onnx_path;

	// create a output csv file, its name is [solver_arg + category].csv
	std::ofstream results_csv(solver_arg + "_" + category + ".csv");
	if (!results_csv.is_open()) {
		std::cerr << "Error: cannot open file '" << solver_arg + "_" + category + ".csv' for writing\n";
		return 1;
	}
	results_csv << "onnx_path, vnnlib_path, result, time\n"; // create header

	bool result = false;
	switch(argc) {
		case 3:
			result = bch_instance(solver_arg, category, bch_path, timeout, results_csv);
			break;
		case 4: 
			result = batch_instances(solver_arg, category, csv_path);
			break;
		case 5:
			result = single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, results_csv, safe_onnx, safe_vnnlib, extra_args);
			break;
		default: // argc == 6, or argc > 6 with extra config args forwarded to the backend
			result = single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, results_csv, safe_onnx, safe_vnnlib, extra_args);
			break;
	}

	return 0;
}
