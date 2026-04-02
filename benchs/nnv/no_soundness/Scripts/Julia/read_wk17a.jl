function read_wk17a_from_mat(path::String, ftype::Union{Type{Float32}, Type{Float64}})
    matfile = matread(path)

    weights = matfile["conv1_weight"] .|> ftype
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	bias = matfile["conv1_bias"] .|> ftype |> vec
	l1_conv1 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)

	weights = matfile["conv2_weight"] .|> ftype
	weights = permutedims(weights, (2,1,3,4))
	weights = reverse(weights, dims=(1,2))
	bias = matfile["conv2_bias"] .|> ftype |> vec
	l2_conv2 = Conv(weights, bias, Flux.relu, stride=2, pad=(1,2,1,2), dilation=1, groups=1)

	weights = matfile["fc1_weight"]' .|> ftype
	bias = matfile["fc1_bias"] .|> ftype |> vec
	l3_fc1 = Dense(weights, bias, Flux.relu)

    weights = matfile["fc2_weight"]' .|> ftype
	bias = matfile["fc2_bias"] .|> ftype |> vec
	l4_logits = Dense(weights, bias, Flux.relu)

	weights = matfile["fc3_weight"]' .|> ftype
	bias = matfile["fc3_bias"] .|> ftype |> vec
	l5_fc3 = Dense(weights, bias, Flux.relu)

	weights = matfile["fc4_weight"]' .|> ftype
	bias = matfile["fc4_bias"] .|> ftype |> vec
	l6_fc5 = Dense(weights, bias, Flux.identity)
	
	model = Chain(
		l1_conv1,
		l2_conv2,
		Flux.flatten,
		l3_fc1,
		l4_logits,
		l5_fc3,
		l6_fc5
	)
	return model
end

function read_wk17a_32bit_adversary()
    m = read_wk17a_from_mat(joinpath(conf.Model_path..., "wk17a_32bit_adversary.mat"), Float64)
    return m
end

function read_wk17a_64bit_adversary()
    m = read_wk17a_from_mat(joinpath(conf.Model_path..., "wk17a_64bit_adversary.mat"), Float64)
    return m
end

function read_wk17a_order_pattern_1_adversary(adv_type::Union{Type{Float32}, Type{Float64}} = Float64)
	p = (adv_type==Float64) ? "f64" : "f32"
	m = read_wk17a_from_mat(joinpath(conf.Model_path..., "wk17a_order_pattern_1_$(p)_adversary.mat"), Float64)
	return m
end

function read_wk17a_order_pattern_2_adversary(adv_type::Union{Type{Float32}, Type{Float64}} = Float64)
	p = (adv_type==Float64) ? "f64" : "f32"
	m = read_wk17a_from_mat(joinpath(conf.Model_path..., "wk17a_order_pattern_2_$(p)_adversary.mat"), Float64)
	return m
end

function read_wk17a_order_pattern_3_adversary()
	m = read_wk17a_from_mat(joinpath(conf.Model_path..., "wk17a_order_pattern_3_f64_adversary.mat"), Float64)
	return m 
end