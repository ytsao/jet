# Copyright 2026 Yi-Nung Tsao
#
# Small ONNX networks and vnnlib properties for `tests/fbarebones_host_test.cu`, written in the
# current directory (`pip install onnx numpy`):
#   m1    ACAS-like: Sub (zero normalization), Flatten, MatMul/Add/Relu x 2, MatMul/Add
#   m5    m1 with a nonzero normalization (a Sub whose constant is not zero)
#   m7    m1 with square layers
#   m2    Gemm (transB = 1) chain
#   m6    Gemm chain whose output is produced by a Flatten
#   m3    residual network (as cersyve)
#   m8    disjunctive property: no top-level comparison
#   acas  the shape of the ACAS Xu networks (5, 6 x 50, 5)
import numpy as np, onnx, sys
from onnx import helper, TensorProto, numpy_helper

rng = np.random.default_rng(7)

def init(name, a):
    return numpy_helper.from_array(np.asarray(a, dtype=np.float32), name)

def save(name, nodes, inits, in_shape, out_name, out_shape):
    g = helper.make_graph(nodes, name,
        [helper.make_tensor_value_info("X", TensorProto.FLOAT, in_shape)],
        [helper.make_tensor_value_info(out_name, TensorProto.FLOAT, out_shape)], inits)
    m = helper.make_model(g, opset_imports=[helper.make_opsetid("", 13)])
    m.ir_version = 8
    onnx.checker.check_model(m)
    onnx.save(m, name + ".onnx")

def W(i, o):  # [in, out]
    return rng.normal(0, 1.0 / np.sqrt(i), size=(i, o))

def B(o):
    return rng.normal(0, 0.3, size=(o,))

def vnnlib(name, n_in, n_out, lo, hi, out_asserts):
    with open(name + ".vnnlib", "w") as f:
        for i in range(n_in): f.write(f"(declare-const X_{i} Real)\n")
        for j in range(n_out): f.write(f"(declare-const Y_{j} Real)\n")
        for i in range(n_in):
            f.write(f"(assert (>= X_{i} {lo[i]:.6f}))\n(assert (<= X_{i} {hi[i]:.6f}))\n")
        for a in out_asserts: f.write(a + "\n")

# m1: ACAS-like, Sub(normalization) -> Flatten -> (MatMul, Add, Relu) x 2 -> MatMul -> Add
def chain_matmul(name, sizes, sub_value):
    nodes, inits = [], []
    inits.append(init("mean", np.full((1, 1, 1, sizes[0]), sub_value)))
    nodes.append(helper.make_node("Sub", ["X", "mean"], ["xs"]))
    nodes.append(helper.make_node("Flatten", ["xs"], ["xf"]))
    cur = "xf"
    for l in range(len(sizes) - 1):
        inits += [init(f"W{l}", W(sizes[l], sizes[l+1])), init(f"b{l}", B(sizes[l+1]))]
        nodes.append(helper.make_node("MatMul", [cur, f"W{l}"], [f"m{l}"]))
        last = l == len(sizes) - 2
        nodes.append(helper.make_node("Add", [f"m{l}", f"b{l}"], ["Y" if last else f"a{l}"]))
        if not last:
            nodes.append(helper.make_node("Relu", [f"a{l}"], [f"r{l}"]))
            cur = f"r{l}"
    save(name, nodes, inits, [1, 1, 1, sizes[0]], "Y", [1, sizes[-1]])

# m2: Gemm(transB=1) chain, optionally followed by an Identity producing the output.
def chain_gemm(name, sizes, trailing_identity=False):
    nodes, inits = [], []
    cur = "X"
    for l in range(len(sizes) - 1):
        inits += [init(f"W{l}", W(sizes[l], sizes[l+1]).T), init(f"b{l}", B(sizes[l+1]))]
        last = l == len(sizes) - 2
        out = ("g_out" if trailing_identity else "Y") if last else f"g{l}"
        nodes.append(helper.make_node("Gemm", [cur, f"W{l}", f"b{l}"], [out], transB=1))
        if not last:
            nodes.append(helper.make_node("Relu", [out], [f"r{l}"]))
            cur = f"r{l}"
    if trailing_identity:
        nodes.append(helper.make_node("Flatten", ["g_out"], ["Y"]))
    save(name, nodes, inits, [1, sizes[0]], "Y", [1, sizes[-1]])

# m3: residual network, as cersyve: x -> A -> relu -> B ; x -> C ; (B + C) -> relu -> D
def residual(name):
    nodes, inits = [], []
    def gemm(nm, inp, i, o, out):
        inits.extend([init(nm + "_W", W(i, o).T), init(nm + "_b", B(o))])
        nodes.append(helper.make_node("Gemm", [inp, nm + "_W", nm + "_b"], [out], transB=1))
    gemm("A", "X", 4, 6, "a"); nodes.append(helper.make_node("Relu", ["a"], ["ra"]))
    gemm("B", "ra", 6, 6, "b")
    gemm("C", "X", 4, 6, "c")
    nodes.append(helper.make_node("Add", ["b", "c"], ["s"]))
    nodes.append(helper.make_node("Relu", ["s"], ["rs"]))
    gemm("D", "rs", 6, 3, "Y")
    save(name, nodes, inits, [1, 4], "Y", [1, 3])

chain_matmul("m1", [5, 8, 7, 3], 0.0)
vnnlib("m1", 5, 3, [-1]*5, [1]*5, ["(assert (<= Y_0 Y_1))", "(assert (<= Y_0 Y_2))"])
chain_matmul("m5", [5, 8, 7, 3], 0.25)          # nonzero normalization
vnnlib("m5", 5, 3, [-1]*5, [1]*5, ["(assert (<= Y_0 Y_1))"])
chain_matmul("m7", [5, 8, 8, 8, 3], 0.0)        # square layers
vnnlib("m7", 5, 3, [-1]*5, [1]*5, ["(assert (>= Y_1 Y_2))", "(assert (<= Y_0 Y_1))"])
chain_gemm("m2", [4, 6, 6, 2])
vnnlib("m2", 4, 2, [-1]*4, [1]*4, ["(assert (<= Y_0 Y_1))"])
chain_gemm("m6", [4, 7, 5, 3], trailing_identity=True)
vnnlib("m6", 4, 3, [-0.5]*4, [0.5]*4, ["(assert (<= Y_1 Y_0))", "(assert (<= Y_2 Y_0))"])
residual("m3")
vnnlib("m3", 4, 3, [-1]*4, [1]*4, ["(assert (<= Y_1 Y_2))"])
# disjunctive property: no top-level comparison, the bytecodes are reified
chain_gemm("m8", [3, 10, 10, 3])
vnnlib("m8", 3, 3, [-1]*3, [1]*3, ["(assert (or (and (<= Y_0 Y_1)) (and (<= Y_0 Y_2))))"])
chain_matmul("acas", [5, 50, 50, 50, 50, 50, 50, 5], 0.0)
vnnlib("acas", 5, 5, [-0.3]*5, [0.3]*5, ["(assert (<= Y_0 Y_1))", "(assert (<= Y_0 Y_2))", "(assert (<= Y_0 Y_3))", "(assert (<= Y_0 Y_4))"])
print("ok")
