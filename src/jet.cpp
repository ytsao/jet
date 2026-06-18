// Copyright 2026 Yi-Nung Tsao

#include "ibex.hpp"
// #include "gurobi.hpp"
// #include "scip.hpp" // compile error with IBEX, they use same object name.
#include "z3.hpp"
#include "utility.hpp"
#include <filesystem>

//#include "test_onnxruntime.hpp"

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

bool single_instance(const std::string& solver_arg, const std::string& category, const std::string& onnx_path, const std::string& vnnlib_path, const double timeout, std::ofstream& results_csv, const std::string& safe_onnx = "", const std::string& safe_vnnlib = "") {
	std::string onnx_name = safe_onnx == "" ? onnx_path : safe_onnx;
	std::string vnnlib_name = safe_vnnlib == "" ? vnnlib_path : safe_vnnlib;
	std::cout << "onnx_name : " << onnx_name << " vnnlib_name : " << vnnlib_name << std::endl;
	const bool use_hc4 = (solver_arg == "ibex-hc4");
	const std::vector<std::string> supported_solvers = {"ibex-default", "ibex-hc4", "gurobi", "z3"};

	if (!use_hc4 && std::find(supported_solvers.begin(), supported_solvers.end(), solver_arg) == supported_solvers.end()) {
		std::cerr << "Error: solver must be [ibex-default, ibex-hc4, gurobi, z3], got '" << solver_arg << "'\n";
		jet::print_usage(solver_arg.c_str());
		return false;
	}

	if (!onnx_path.empty()) {
		if (solver_arg == "ibex-default" || solver_arg == "ibex-hc4") {
			jet::IBEX ibex_verifier(vnnlib_path, onnx_path);
			const std::string instance_name = "./" + solver_arg + "/" + onnx_name + "_" + vnnlib_name + ".bch";
			if (ibex_verifier.execute()) {
				jet::fly(ibex_verifier, timeout, use_hc4, instance_name.c_str(), onnx_path, vnnlib_path, results_csv);
			}
			std::filesystem::remove(instance_name);
		}
		else if (solver_arg == "gurobi") {
			/*jet::GUROBI gurobi_verifier(vnnlib_path, onnx_path);
			const std::string instance_name = "./gurobi/" + onnx_name + "_" + vnnlib_name + ".lp";
			if (gurobi_verifier.execute()) {
				jet::fly(gurobi_verifier, timeout, instance_name.c_str(), onnx_path, vnnlib_path, results_csv);
			}
			std::filesystem::remove(instance_name);*/
		}
		else if (solver_arg == "z3") {
			jet::Z3 z3_verifier(vnnlib_path, onnx_path);
			const std::string instance_name = "./z3/" + onnx_name + "_" + vnnlib_name + ".smt2";
			if (z3_verifier.execute()) {
				jet::fly(z3_verifier, timeout * 1000, instance_name.c_str(), onnx_path, vnnlib_path, results_csv);
			}
			std::filesystem::remove(instance_name);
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
	// // 初始化 CPU 環境
	//    Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "CPU_Test");
	//    Ort::SessionOptions session_options; // 保持預設即為純 CPU 模式
	//
	//    const char* model_path = "../benchs/nnv/no_soundness/Models/ONNX/wk17a_32bit_adversary.onnx";
	//
	//    try {
	//        // 載入 CPU 模型
	//        Ort::Session session(env, model_path, session_options);
	//        std::cout << "成功在 Laptop CPU 上載入模型！" << std::endl;
	//
	//        // 模擬測試數據：1 個樣本，784 個輸入神經元
	//        int batch_size = 1;
	//        int num_inputs = 784;
	//        std::vector<float> h_input_centers(num_inputs, 0.1f); // 假設目前區間中心點都是 0.5
	//
	//        // 執行反向傳播提取梯度
	//        back_propagation_cpu(h_input_centers.data(), batch_size, num_inputs, session);
	//
	//    } catch (const std::exception& e) {
	//        std::cerr << "執行失敗: " << e.what() << std::endl;
	//    }
	// return 0;
	//
	if (argc < 3 || argc > 6) {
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
	const double timeout = argc == 6 ? std::stod(argv[5]) : 999999; 
	// const std::string dir_path = "../../data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
	const std::string dir_path = "../../vnn_bench/benchmarks/data/vnncomp2025_benchmarks/benchmarks/" + category + "/";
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
			result = single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, results_csv, safe_onnx, safe_vnnlib);	
			break;
		case 6:
			result = single_instance(solver_arg, category, onnx_path, vnnlib_path, timeout, results_csv, safe_onnx, safe_vnnlib);
			break;	
	}

	return 0;
}
