#include "parser.hpp"
#include "utility.hpp"

// #include <iostream>
// #include <cfenv>    // 控制捨入模式
// #include <cfloat>   // 包含 FLT_MAX
// #include <iomanip>
// #include <cmath>

// // 確保編譯器不會優化掉捨入模式的切換
// #pragma STDC FENV_ACCESS ON

// int main() {
//     float max_val = FLT_MAX;
//     float tiny_val = 0.1f; // 注意：0.1 在 float 中是近似值

//     // 使用科學記號法來觀察巨大的數值
//     std::cout << std::scientific << std::setprecision(7);
//     std::cout << "單精度最大值 (FLT_MAX): " << max_val << "\n\n";

//     // --- 1. 標準捨入模式 (Round to Nearest) ---
//     std::fesetround(FE_TONEAREST);
//     float result_near = max_val + tiny_val;
    
//     std::cout << "--- 模式: 捨入至最近值 (預設) ---" << "\n";
//     std::cout << "FLT_MAX + 0.1f = " << result_near << "\n";
//     std::cout << "結果是否沒變? " << (result_near == max_val ? "是 (因為 0.1 遠小於 ULP)" : "否") << "\n\n";

//     // --- 2. 向上捨入 (Round Toward Infinity) ---
//     std::fesetround(FE_UPWARD);
//     float result_up = max_val + tiny_val;

//     std::cout << "--- 模式: 向正無限大捨入 (區間算術上界做法) ---" << "\n";
//     std::cout << "FLT_MAX + 0.1f = " << result_up << "\n";
//     if (std::isinf(result_up)) {
//         std::cout << "結論：在向上捨入下，結果直接溢出為 inf。\n";
//     }

//     // 情況 A: 最小正數 FLT_MIN
//     float fmin = FLT_MIN;
//     std::cout << "1. 最小正數 (FLT_MIN): " << fmin << "\n";
//     std::cout << "   FLT_MIN + 0.1f = " << (fmin + tiny_val) << " (結果變成了 0.1)\n\n";

//     // 情況 B: 最大負數 -FLT_MAX
//     float negative_max = -FLT_MAX;
//     std::cout << "2. 最大負數 (-FLT_MAX): " << negative_max << "\n";

//     // 向下捨入模式 (區間下界常用)
//     std::fesetround(FE_DOWNWARD);
//     std::cout << "   --- 模式: 向負無限大捨入 (向下) ---\n";
//     std::cout << "   -FLT_MAX + 0.1f = " << (negative_max + tiny_val) << " (維持不變)\n";

//     // 向上捨入模式 (區間上界常用)
//     std::fesetround(FE_UPWARD);
//     float res_up = negative_max + tiny_val;
//     std::cout << "   --- 模式: 向正無限大捨入 (向上) ---\n";
//     std::cout << "   -FLT_MAX + 0.1f = " << res_up << "\n";
//     if (res_up > negative_max) {
//         std::cout << "   結果變大了（往 0 的方向移動了）。\n";
//     }

//     return 0;
// }

int main(int argc, char** argv) {
	if (argc != 3 && argc != 4) {
		jet::print_usage(argv[0]);
		return 1;
	}

	const std::string solver_arg = argv[1];
	const std::string input_path = argv[2];
	const std::string vnnlib_path = argv[2];
	const std::string onnx_path = argc == 4 ? argv[3] : "";
	const bool use_hc4 = (solver_arg == "hc4");
	const bool use_default = (solver_arg == "default");

	if (!use_hc4 && !use_default) {
		std::cerr << "Error: solver must be 'hc4' or 'default', got '" << solver_arg << "'\n";
		jet::print_usage(argv[0]);
		return 1;
	}

	if (!onnx_path.empty()) {
		jet::Parser parser(vnnlib_path, onnx_path);
		if (parser.execute()) {
			jet::save_system_to_file(parser.get_system(), "(vnnlib+onnx).bch");
			jet::fly(parser, use_hc4, "(vnnlib+onnx)");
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