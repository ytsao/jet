using Pkg
Pkg.activate(".")

using MAT
using Flux
using LinearAlgebra

include("Confs/load_configs.jl")
conf = get_configs()

function add_wk17a_precision_adversary_flux(adv_type::Union{Type{Float32}, Type{Float64}}, ftype::Union{Type{Float32}, Type{Float64}}=Float64; wk17a_path::String = joinpath(conf.DCO_Networks_path..., "wk17a", "wk17a.mat"))
    matfile = matread(wk17a_path)

	# Conv block
	# C1
	weights = matfile["conv1/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = weights .|> ftype

	bias = matfile["conv1/bias"] .|> ftype |> vec
	l1_conv1 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)

	# C2
	weights = matfile["conv2/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = cat(weights, zeros(4,4,16,1); dims=4)
	weights = weights .|> ftype

	bias = hcat(matfile["conv2/bias"], 1)
	bias = bias .|> ftype |> vec
	l2_conv2 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)


	# Fully-Connected block

	# FC1
	weights = vcat(matfile["fc1/weight"], zeros(49, 100))
	adv_connector_weight = zeros(1617, 1)
	adv_connector_weight[end] = 2^24
	adv_connector_weight[end-1] = 1
	weights = hcat(weights, adv_connector_weight)
	weights = weights' .|> ftype

	bias = hcat(matfile["fc1/bias"], -2^24)
	bias = bias .|> ftype |> vec
	l3_fc1 = Dense(weights, bias, Flux.relu)

	#FC2
	weights = hcat(vcat(matfile["logits/weight"], zeros(1, 10)), zeros(101,2))

	if adv_type == Float32
		weights[end, end-1] = -2
		weights[end, end] = 1

		bias = hcat(matfile["logits/bias"] .+ 1000, 1, 0)
	else
		weights[end, end-1] = 1
		weights[end, end] = -2

		bias = hcat(matfile["logits/bias"] .+ 1000, 0, 1)
	end

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l4_fc2 = Dense(weights, bias, Flux.relu)


	# FC3
	logit_weights = zeros(12, 10)
	logit_weights[diagind(logit_weights)] .= 1
	logit_weights[end-1, :] .= -2000

	shifted_weights = zeros(12, 10)
	shifted_weights[1:9, :] .= logit_weights[2:10, :]
	shifted_weights[10, :] .= logit_weights[1, :]
	shifted_weights[end, :] .= -2000

	weights = hcat(logit_weights, shifted_weights)
	bias = zeros(20)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l5_fc3 = Dense(weights, bias, Flux.relu)


	# FC4
	_weights = zeros(10, 10)
	_weights[diagind(_weights)] .= 1
	weights = vcat(_weights, _weights)
	bias = zeros(10)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l6_fc4 = Dense(weights, bias, Flux.identity)

	model = Chain(
		l1_conv1,
		l2_conv2,
		Flux.flatten,
		l3_fc1,
		l4_fc2,
		l5_fc3,
		l6_fc4
	)
	return model

end

# o/h + o/h + ... + o/h + 1 - o/h - o/h - ... - o/h based 
function add_wk17a_order_pattern_1_adversary(add_kernel::Int64 = 3, ftype::Union{Type{Float32}, Type{Float64}}=Float64; attack_type::Union{Type{Float32}, Type{Float64}}=Float64, wk17a_path::String = joinpath(conf.DCO_Networks_path..., "wk17a", "wk17a.mat"))
    matfile = matread(wk17a_path)

	omega = (attack_type == Float64) ? 2.0^53 : 2.0^24

	# Conv block
	# C1
	weights = matfile["conv1/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = weights .|> ftype

	bias = matfile["conv1/bias"] .|> ftype |> vec
	l1_conv1 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)
	
	# add_kernel * 49 new neuron is added. 

	# C2
	weights = matfile["conv2/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = cat(weights, zeros(4, 4, 16, add_kernel); dims=4)
	weights = weights .|> ftype

	bias = hcat(matfile["conv2/bias"], ones(add_kernel)...)
	bias = bias .|> ftype |> vec
	l2_conv2 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)


	# Fully-Connected block

	# FC1
	weights = vcat(matfile["fc1/weight"], zeros(add_kernel * 49, 100))
	adv_connector_weight = zeros(1568 + add_kernel * 49, 1)

	s_index = length(adv_connector_weight) - add_kernel * 49 + 1
	for sample_idx = 1:15
		adv_connector_weight[s_index:s_index + 3] .= omega/4
		adv_connector_weight[s_index + 4] = 1
		adv_connector_weight[s_index + 5:s_index + 8] .= -omega/4
		s_index += 9
	end


	weights = hcat(weights, adv_connector_weight)
	weights = weights' .|> ftype

	bias = hcat(matfile["fc1/bias"], 0)
	bias = bias .|> ftype |> vec
	l3_fc1 = Dense(weights, bias, Flux.relu)

	#FC2
	weights = hcat(vcat(matfile["logits/weight"], zeros(1, 10)), zeros(101,2))
	weights[end, end-1] = 1
	weights[end, end] = -2
	bias = hcat(matfile["logits/bias"] .+ 1000, 0, 1)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l4_fc2 = Dense(weights, bias, Flux.relu)


	# FC3
	logit_weights = zeros(12, 10)
	logit_weights[diagind(logit_weights)] .= 1
	logit_weights[end-1, :] .= -2000

	shifted_weights = zeros(12, 10)
	shifted_weights[1:9, :] .= logit_weights[2:10, :]
	shifted_weights[10, :] .= logit_weights[1, :]
	shifted_weights[end, :] .= -2000

	weights = hcat(logit_weights, shifted_weights)
	bias = zeros(20)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l5_fc3 = Dense(weights, bias, Flux.relu)


	# FC4
	_weights = zeros(10, 10)
	_weights[diagind(_weights)] .= 1
	weights = vcat(_weights, _weights)
	bias = zeros(10)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l6_fc4 = Dense(weights, bias, Flux.identity)

	model = Chain(
		l1_conv1,
		l2_conv2,
		Flux.flatten,
		l3_fc1,
		l4_fc2,
		l5_fc3,
		l6_fc4
	)
	return model

end

# 2/i + 2/i + ... + 2/i + 2^53 based
function add_wk17a_order_pattern_2_adversary(add_kernel::Int64 = 15, ftype::Union{Type{Float32}, Type{Float64}}=Float64; attack_type::Union{Type{Float32}, Type{Float64}}=Float64, wk17a_path::String = joinpath(conf.DCO_Networks_path..., "wk17a", "wk17a.mat"))
    matfile = matread(wk17a_path)

	omega = (attack_type == Float64) ? 2.0^53 : 2.0^24

	# Conv block
	# C1
	weights = matfile["conv1/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = weights .|> ftype

	bias = matfile["conv1/bias"] .|> ftype |> vec
	l1_conv1 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)
	
	# add_kernel * 49 new neuron is added. 

	# C2
	weights = matfile["conv2/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = cat(weights, zeros(4, 4, 16, add_kernel); dims=4)
	weights = weights .|> ftype

	bias = hcat(matfile["conv2/bias"], ones(add_kernel)...)
	bias = bias .|> ftype |> vec
	l2_conv2 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)


	# Fully-Connected block

	# FC1
	weights = vcat(matfile["fc1/weight"], zeros(add_kernel * 49, 100))
	adv_connector_weight = zeros(1568 + add_kernel * 49, 1)

	s_index = length(adv_connector_weight) - add_kernel * 49 + 1
	new_small = Int64(floor(log2(add_kernel * 49 - 1)))

	adv_connector_weight[end-(2^new_small):end-1] .= 2.0/(2.0^new_small)
	adv_connector_weight[end] = omega


	weights = hcat(weights, adv_connector_weight)
	weights = weights' .|> ftype

	bias = hcat(matfile["fc1/bias"], -1*omega)
	bias = bias .|> ftype |> vec
	l3_fc1 = Dense(weights, bias, Flux.relu)

	#FC2
	weights = hcat(vcat(matfile["logits/weight"], zeros(1, 10)), zeros(101,2))
	weights[end, end-1] = -2
	weights[end, end] = 1
	bias = hcat(matfile["logits/bias"] .+ 1000, 1, 0)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l4_fc2 = Dense(weights, bias, Flux.relu)


	# FC3
	logit_weights = zeros(12, 10)
	logit_weights[diagind(logit_weights)] .= 1
	logit_weights[end-1, :] .= -2000

	shifted_weights = zeros(12, 10)
	shifted_weights[1:9, :] .= logit_weights[2:10, :]
	shifted_weights[10, :] .= logit_weights[1, :]
	shifted_weights[end, :] .= -2000

	weights = hcat(logit_weights, shifted_weights)
	bias = zeros(20)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l5_fc3 = Dense(weights, bias, Flux.relu)


	# FC4
	_weights = zeros(10, 10)
	_weights[diagind(_weights)] .= 1
	weights = vcat(_weights, _weights)
	bias = zeros(10)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l6_fc4 = Dense(weights, bias, Flux.identity)

	model = Chain(
		l1_conv1,
		l2_conv2,
		Flux.flatten,
		l3_fc1,
		l4_fc2,
		l5_fc3,
		l6_fc4
	)
	return model

end


function add_wk17a_order_pattern_3_adversary(add_kernel::Int64 = 15, ftype::Union{Type{Float32}, Type{Float64}}=Float64; attack_type::Union{Type{Float32}, Type{Float64}}=Float64, wk17a_path::String = joinpath(conf.DCO_Networks_path..., "wk17a", "wk17a.mat"))
    matfile = matread(wk17a_path)

	# omega = 2.0^53
	omega = (attack_type == Float64) ? 2.0^53 : 2.0^24

	# Conv block
	# C1
	weights = matfile["conv1/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = weights .|> ftype

	bias = matfile["conv1/bias"] .|> ftype |> vec
	l1_conv1 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)
	
	# add_kernel * 49 new neuron is added. 

	# C2
	weights = matfile["conv2/weight"]
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	weights = cat(weights, zeros(4, 4, 16, add_kernel); dims=4)
	weights = weights .|> ftype

	bias = hcat(matfile["conv2/bias"], ones(add_kernel)...)
	bias = bias .|> ftype |> vec
	l2_conv2 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)


	# Fully-Connected block

	# FC1
	weights = vcat(matfile["fc1/weight"], zeros(add_kernel * 49, 100))
	adv_connector_weight = zeros(1568 + add_kernel * 49, 1)

	adv_connector_weight[end-512:end-1] .= 1.0
	adv_connector_weight[end] = omega

	weights = hcat(weights, adv_connector_weight)
	weights = weights' .|> ftype

	bias = hcat(matfile["fc1/bias"], -omega)
	bias = bias .|> ftype |> vec
	l3_fc1 = Dense(weights, bias, Flux.relu)

	#FC2
	weights = hcat(vcat(matfile["logits/weight"], zeros(1, 10)), zeros(101,2))
	weights[end, end-1] = -2
	weights[end, end] = 1
	bias = hcat(matfile["logits/bias"] .+ 1000, 1, 0)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l4_fc2 = Dense(weights, bias, Flux.relu)


	# FC3
	logit_weights = zeros(12, 10)
	logit_weights[diagind(logit_weights)] .= 1
	logit_weights[end-1, :] .= -2000

	shifted_weights = zeros(12, 10)
	shifted_weights[1:9, :] .= logit_weights[2:10, :]
	shifted_weights[10, :] .= logit_weights[1, :]
	shifted_weights[end, :] .= -2000

	weights = hcat(logit_weights, shifted_weights)
	bias = zeros(20)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l5_fc3 = Dense(weights, bias, Flux.relu)


	# FC4
	_weights = zeros(10, 10)
	_weights[diagind(_weights)] .= 1
	weights = vcat(_weights, _weights)
	bias = zeros(10)

	weights = weights' .|> ftype
	bias = bias .|> ftype |> vec
	l6_fc4 = Dense(weights, bias, Flux.identity)

	model = Chain(
		l1_conv1,
		l2_conv2,
		Flux.flatten,
		l3_fc1,
		l4_fc2,
		l5_fc3,
		l6_fc4
	)
	return model

end

abstract type OrderSmall end
abstract type OrderLarge end
abstract type OrderLarge2 end

function save_adversarial_model(adv_type::Union{Type{Float32}, Type{Float64}, Type{OrderSmall}, Type{OrderLarge}, Type{OrderLarge2}}, output_name::String, adv_prec_in_order=Float64, output_path::String=joinpath(conf.Model_path...), ftype::Union{Type{Float32}, Type{Float64}}=Float64)
	wk17a_path = joinpath(conf.Model_path..., "wk17a.mat")

	if adv_type in [Float32, Float64]
		model = add_wk17a_precision_adversary_flux(adv_type, ftype, wk17a_path=wk17a_path)
	elseif adv_type == OrderSmall
		model = add_wk17a_order_pattern_1_adversary(attack_type = adv_prec_in_order, wk17a_path=wk17a_path)
	elseif adv_type == OrderLarge
		model = add_wk17a_order_pattern_2_adversary(attack_type = adv_prec_in_order, wk17a_path=wk17a_path)
	elseif adv_type == OrderLarge2
		model = add_wk17a_order_pattern_3_adversary(attack_type = adv_prec_in_order, wk17a_path=wk17a_path)
	else
		error("Unknown type: $(adv_type)")
	end

	params = Dict()

	fc_index = 1
	conv_index = 1

	for layer in model
		if isa(layer, typeof(Flux.flatten)) continue end

		if isa(layer, Dense)
			params["fc$(fc_index)_weight"] = layer.weight |> transpose |> copy
			params["fc$(fc_index)_bias"] = layer.bias

			fc_index += 1
		elseif isa(layer, Conv)
			_weights = reverse(layer.weight, dims=(1,2))
        	_weights = permutedims(_weights, (2,1,3,4))

			params["conv$(conv_index)_weight"] = _weights
			params["conv$(conv_index)_bias"] = layer.bias

			conv_index += 1
		else
			error("Unknown layer type: $(typeof(layer))")
		end

	end

	matwrite(joinpath(output_path, output_name), params)
	println("Model is saved to: $(joinpath(output_path, output_name))")
end

save_adversarial_model(Float32, "wk17a_32bit_adversary.mat")
save_adversarial_model(Float64, "wk17a_64bit_adversary.mat")

save_adversarial_model(OrderSmall, "wk17a_order_pattern_1_f32_adversary.mat", Float32)
save_adversarial_model(OrderLarge, "wk17a_order_pattern_2_f32_adversary.mat", Float32)
save_adversarial_model(OrderLarge2, "wk17a_order_pattern_3_f32_adversary.mat", Float32)

save_adversarial_model(OrderSmall, "wk17a_order_pattern_1_f64_adversary.mat", Float64)
save_adversarial_model(OrderLarge, "wk17a_order_pattern_2_f64_adversary.mat", Float64)
save_adversarial_model(OrderLarge2, "wk17a_order_pattern_3_f64_adversary.mat", Float64)