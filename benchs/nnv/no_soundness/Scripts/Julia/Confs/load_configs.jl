using JSON3

function get_configs()
    return JSON3.read(joinpath(".", "..", "configs.json"))
end
