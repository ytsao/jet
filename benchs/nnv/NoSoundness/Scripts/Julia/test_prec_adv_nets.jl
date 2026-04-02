using Pkg
Pkg.activate(".")

using MAT
using Flux
using LinearAlgebra
using MLDatasets 

include("Confs/load_configs.jl")
conf = get_configs()
# p = joinpath(conf.DCO_Networks_path)
# include(joinpath(p, "julia", "wk17a_flux.jl"))

include("read_wk17a.jl")

function test_model(model::Flux.Chain, test_info::String, input_type::Union{Type{Float32}, Type{Float64}})
    test_x, test_y = MLDatasets.MNIST(split=:test, Tx=input_type)[:]

    test_x = Flux.unsqueeze(test_x, 3)
    test_y = Flux.onehotbatch(test_y, 0:9)

    acc = sum(Flux.onecold(model(test_x)) .== Flux.onecold(test_y)) / 10000

    println("$(test_info). Accuracy: $(acc) %")
end

function test_main()
    m_32adv_32p = read_wk17a_32bit_adversary() |> f32
    m_32adv_64p = read_wk17a_32bit_adversary()

    test_model(m_32adv_32p, "Model evaluated on 32 bit, with 32 bit adversarial config", Float32)
    test_model(m_32adv_64p, "Model evaluated on 64 bit, with 32 bit adversarial config", Float64)

    m_64adv_32p = read_wk17a_64bit_adversary() |> f32
    m_64adv_64p = read_wk17a_64bit_adversary()

    test_model(m_64adv_32p, "Model evaluated on 32 bit, with 64 bit adversarial config", Float32)
    test_model(m_64adv_64p, "Model evaluated on 64 bit, with 64 bit adversarial config", Float64)
end

test_main()