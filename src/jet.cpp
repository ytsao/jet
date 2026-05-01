#include "ibex.hpp"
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
	const std::string instance_name = p.stem().string() + ".bch";
	const bool use_hc4 = (solver_arg == "hc4");
	const bool use_default = (solver_arg == "default");

	if (!use_hc4 && !use_default) {
		std::cerr << "Error: solver must be 'hc4' or 'default', got '" << solver_arg << "'\n";
		jet::print_usage(argv[0]);
		return 1;
	}

	if (!onnx_path.empty()) {
		jet::IBEX ibex_verifier(vnnlib_path, onnx_path);
		if (ibex_verifier.execute()) {
			jet::fly(ibex_verifier, use_hc4, instance_name.c_str());
		}
	} else {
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
