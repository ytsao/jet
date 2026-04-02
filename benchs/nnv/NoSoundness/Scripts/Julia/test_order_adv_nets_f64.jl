using Pkg
Pkg.activate(".")

using MAT
using Flux
using Flux: Data.DataLoader
using LinearAlgebra
using MLDatasets
using CUDA
using cuDNN
using MLDatasets

include("Confs/load_configs.jl")
conf = get_configs()
# p = joinpath(conf.DCO_Networks_path)
# include(joinpath(p, "julia", "wk17a_flux.jl"))

include("read_wk17a.jl")

function main()
    m_cpu_pattern_1 = read_wk17a_order_pattern_1_adversary()
    m_gpu_pattern_1 = f64(gpu(read_wk17a_order_pattern_1_adversary()))

    m_cpu_pattern_2 = read_wk17a_order_pattern_2_adversary()
    m_gpu_pattern_2 = f64(gpu(read_wk17a_order_pattern_2_adversary()))

    m_cpu_pattern_3 = read_wk17a_order_pattern_3_adversary()
    m_gpu_pattern_3 = f64(gpu(read_wk17a_order_pattern_3_adversary()))

    test_x, test_y = MLDatasets.MNIST(split=:test, Tx=Float64)[:]
    test_x = Flux.unsqueeze(test_x, 3)
    test_y = Flux.onehotbatch(test_y, 0:9)

    batch_size = 2

    cpu_loader = DataLoader((test_x, test_y), batchsize = batch_size)
    gpu_loader = DataLoader((test_x, test_y), batchsize = batch_size) |> gpu

    cpu_acc = 0
    gpu_acc = 0

    cpu_acc_2 = 0
    gpu_acc_2 = 0

    cpu_acc_3 = 0
    gpu_acc_3 = 0

    for (cpu_data, gpu_data) in zip(cpu_loader, gpu_loader)

        cpu_out = m_cpu_pattern_1(cpu_data[1])
        gpu_out = m_gpu_pattern_1(f64(gpu_data[1]))

        cpu_out_2 = m_cpu_pattern_2(cpu_data[1])
        gpu_out_2 = m_gpu_pattern_2(f64(gpu_data[1]))

        cpu_out_3 = m_cpu_pattern_3(cpu_data[1])
        gpu_out_3 = m_gpu_pattern_3(f64(gpu_data[1]))

        cpu_acc += sum(Flux.onecold(cpu_out) .== Flux.onecold(cpu_data[2]))
        gpu_acc += sum(Flux.onecold(gpu_out) .== Flux.onecold(gpu_data[2]))

        cpu_acc_2 += sum(Flux.onecold(cpu_out_2) .== Flux.onecold(cpu_data[2]))
        gpu_acc_2 += sum(Flux.onecold(gpu_out_2) .== Flux.onecold(gpu_data[2]))

        cpu_acc_3 += sum(Flux.onecold(cpu_out_3) .== Flux.onecold(cpu_data[2]))
        gpu_acc_3 += sum(Flux.onecold(gpu_out_3) .== Flux.onecold(gpu_data[2]))
    end

    println("Batch size: $(batch_size)")

    println("Wk17a (pattern 1) order adversary accuracy on CPU: $(cpu_acc)")
    println("Wk17a (pattern 1) order adversary accuracy on GPU: $(gpu_acc)")

    println("Wk17a (pattern 2) order adversary accuracy on CPU: $(cpu_acc_2)")
    println("Wk17a (pattern 2) order adversary accuracy on GPU: $(gpu_acc_2)")

    println("Wk17a (pattern 3) order adversary accuracy on CPU: $(cpu_acc_3)")
    println("Wk17a (pattern 3) order adversary accuracy on GPU: $(gpu_acc_3)")
end

main()

