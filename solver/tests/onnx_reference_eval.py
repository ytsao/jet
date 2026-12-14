# Copyright 2026 Yi-Nung Tsao
#
# Reference evaluation of an ONNX graph in float64 with numpy, for the operations that `parse_network`
# of `-arch jet` reads (MatMul, Gemm, Add, Sub, Mul, Relu, Sigmoid, Flatten, Reshape, Identity), to compare with
# `EVAL_INPUT=<file> tests/jet_parsing_check ...`.
# Usage: python3 tests/onnx_reference_eval.py <model.onnx> <input file>
import sys, onnx, numpy as np
from onnx import numpy_helper
m = onnx.load(sys.argv[1]); x = np.loadtxt(sys.argv[2], dtype=np.float64)
init = {t.name: numpy_helper.to_array(t).astype(np.float64) for t in m.graph.initializer}
vals = dict(init)
inp = [i.name for i in m.graph.input if i.name not in init][0]
vals[inp] = x.reshape(1, -1)
for n in m.graph.node:
    a = [vals[i] for i in n.input if i]
    op = n.op_type; at = {q.name: onnx.helper.get_attribute_value(q) for q in n.attribute}
    if op == 'Constant': vals[n.output[0]] = numpy_helper.to_array(at['value']).astype(np.float64); continue
    if op == 'MatMul': r = a[0] @ a[1]
    elif op == 'Gemm':
        A, B = a[0], a[1]
        if at.get('transB', 0): B = B.T
        r = A @ B + (a[2] if len(a) > 2 else 0)
    elif op == 'Add': r = a[0] + a[1]
    elif op == 'Sub': r = a[0] - a[1]
    elif op == 'Mul': r = a[0] * a[1]
    elif op == 'Relu': r = np.maximum(a[0], 0)
    elif op == 'Sigmoid': r = 1.0 / (1.0 + np.exp(-a[0]))
    elif op in ('Flatten', 'Reshape', 'Identity'): r = a[0].reshape(1, -1)
    else: raise Exception(op)
    vals[n.output[0]] = r
print('eval: ' + ' '.join('%.9g' % v for v in vals[m.graph.output[0].name].flatten()))
