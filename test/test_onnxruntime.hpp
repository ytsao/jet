#include "onnxruntime-linux-x64-gpu-1.26.0/include/onnxruntime_cxx_api.h"
#include <iostream>
#include <vector>
#include <cmath>
#include <numeric>

// 您的 CPU 版反向傳播梯度提取函數
void back_propagation_cpu(float* h_input_centers, int batch_size, int num_inputs, Ort::Session& session) {
    // 1. 在 CPU (Host) 上設定記憶體資訊
    Ort::MemoryInfo cpu_mem_info = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);

    // 2. 將 CPU 上的數值指針包裝成 Ort::Value (零拷貝)
    // 📍 修正：將 input_dims 改為模型預期的 4 維 (4D Tensor)
    // 假設 num_inputs 是 784，我們將其展開為 1 通道、28 高、28 寬 (1, 1, 28, 28)
    // 如果您的網路是 CIFAR (3 通道 32x32 = 3072)，請改為 { static_cast<int64_t>(batch_size), 3, 32, 32 }
    int64_t height = static_cast<int64_t>(std::sqrt(num_inputs)); // 自動動態計算，若 784 則為 28
    int64_t width = height;
    int64_t channels = 1; // 預設單通道 (如 MNIST)
    // 如果算出來不是整數 (例如其他非圖片網路)，您可以根據驗證模型的實際預期直接硬編碼如 {1, 1, 1, num_inputs}
    std::vector<int64_t> input_dims = { static_cast<int64_t>(batch_size), channels, height, width };
    size_t total_elements = batch_size * num_inputs;

    // 2. 將 CPU 上的數值指針包裝成 Ort::Value (零拷貝) - 保持不變
    Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
        cpu_mem_info,
        h_input_centers,     
        total_elements,
        input_dims.data(), 
        input_dims.size()
    );

    // 3. 設定與 ONNX 模型對齊的輸入/輸出節點名稱
    Ort::RunOptions run_opts;

    // =================================================================
    // 🔍 偵測 ONNX 模型真實節點名稱的調試代碼
    // =================================================================
    Ort::AllocatorWithDefaultOptions allocator;

    // 1. 獲取真實的輸入節點名稱
    Ort::AllocatedStringPtr input_name_alloc = session.GetInputNameAllocated(0, allocator);
    std::string real_input_name = input_name_alloc.get();

    // 2. 獲取真實的輸出節點名稱
    Ort::AllocatedStringPtr output_name_alloc = session.GetOutputNameAllocated(0, allocator);
    std::string real_output_name = output_name_alloc.get();

    std::cout << "\n====================================" << std::endl;
    std::cout << "🔍 ONNX 模型節點真實對齊資訊：" << std::endl;
    std::cout << "模型預期的輸入名稱 (Input Name) : " << real_input_name << std::endl;
    std::cout << "模型預期的輸出名稱 (Output Name): " << real_output_name << std::endl;
    std::cout << "====================================\n" << std::endl;


    const char* input_names[] = { real_input_name.c_str() };
    const char* output_names[] = { real_output_name.c_str() };
    const char* const* input_names_ptr = input_names;
    const char* const* output_names_ptr = output_names;
    
    // =================================================================
    // 4. 加上 錯誤捕捉 的 Session::Run
    // =================================================================
    std::vector<Ort::Value> output_tensors;
    try {
        output_tensors = session.Run(
            run_opts,
            input_names_ptr,
            &input_tensor, 
            1, 
            output_names_ptr,
            1
        );
    } catch (const Ort::Exception& ort_e) {
        std::cerr << "\n❌ ONNX Runtime 執行期崩潰！" << std::endl;
        std::cerr << "錯誤代碼: " << ort_e.GetOrtErrorCode() << std::endl;
        std::cerr << "詳細原因: " << ort_e.what() << std::endl;
        throw; // 繼續拋出讓程式終止
    } catch (const std::exception& e) {
        std::cerr << "\n❌ 標準標準異常: " << e.what() << std::endl;
        throw;
    }


    // 5. 提取 CPU 上的梯度指標
    std::cout << "output_tensors.size() = " << output_tensors.size() << std::endl;
    float* h_gradients = output_tensors[0].GetTensorMutableData<float>();

    // =================================================================
    // 💡 測試列印：在 CPU 上我們可以直接用 std::cout 觀測梯度！
    // =================================================================
    std::cout << "\n--- CPU 梯度調試觀測 (第一個樣本) ---" << std::endl;
    for (int i = 0; i < num_inputs; ++i) {
        std::cout << "輸入神經元 [" << i << "] 的梯度: " << h_gradients[i] << std::endl;
    }
}