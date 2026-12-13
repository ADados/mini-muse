"""Quantize the streaming MixedNet to int8 and lower it to one ESP-NN delegate
call, the contract the firmware's runner (ww_runner_espnn.cpp) binds:

  inputs  x int8 [1,40,3,1], h0..h5 int8 (ww_model.h shapes)
  outputs p int8 [1,1] (scale 1/256, zero point -128), h0'..h5' int8,
          each state's output with its input's qparams
  graph inputs and outputs not memory planned, no CPU operators.
"""

import argparse
import json
from pathlib import Path

import numpy as np
import torch
from torchao.quantization.pt2e.quantize_pt2e import convert_pt2e, prepare_pt2e
from torchao.quantization.pt2e.quantizer import (FixedQParamsQuantizationSpec, QuantizationAnnotation,
                                                 SharedQuantizationSpec)
from torchao.quantization.pt2e.quantizer.quantizer import Q_ANNOTATION_KEY

from executorch.backends.espressif import EspNNQuantizer
import executorch.kernels.quantized  # noqa: F401
from executorch.backends.espressif.partition.espnn_partitioner import EspNNPartitioner
from executorch.exir import EdgeCompileConfig, ExecutorchBackendConfig, to_edge
from executorch.exir.backend.canonical_partitioners.duplicate_dequant_node_pass import (
    DuplicateDequantNodePass,
)
from executorch.exir.passes import MemoryPlanningPass
from executorch.exir.passes.quantize_io_pass import QuantizeInputs, QuantizeOutputs

from model import STATE_CHANNELS, STATE_LENGTHS, MixedNet, StreamingMixedNet, zero_states

SIGMOID_OUT = FixedQParamsQuantizationSpec(
    dtype=torch.int8, scale=1.0 / 256.0, zero_point=-128, quant_min=-128, quant_max=127,
    qscheme=torch.per_tensor_affine,
)
# microWakeWord's input quantization (features 0..26), as ww_model.h has it.
INPUT_SCALE = float(torch.tensor(26.0 / 255.0, dtype=torch.float32))
FEATURE_IN = FixedQParamsQuantizationSpec(
    dtype=torch.int8, scale=INPUT_SCALE, zero_point=-128, quant_min=-128, quant_max=127,
    qscheme=torch.per_tensor_affine,
)


class WakeQuantizer(EspNNQuantizer):
    """EspNNQuantizer with the sigmoid's output fixed at 1/256, -128 (the
    firmware reads the probability as (q + 128) / 256) and the feature input
    and its ring buffer fixed at microWakeWord's 26/255, -128."""

    def annotate(self, model):
        model = super().annotate(model)
        for node in model.graph.nodes:
            if node.op == "call_function" and node.target == torch.ops.aten.cat.default:
                ins = node.args[0]
                if all(isinstance(i, torch.fx.Node) and i.op == "placeholder" for i in ins):
                    first = ins[0]
                    shared = SharedQuantizationSpec((first, node))
                    node.meta[Q_ANNOTATION_KEY] = QuantizationAnnotation(
                        input_qspec_map={first: FEATURE_IN, **{i: shared for i in ins[1:]}},
                        output_qspec=shared, _annotated=True)
                    # Its consumers read it with the same qparams (no requantize).
                    for user in node.users:
                        ann = user.meta.get(Q_ANNOTATION_KEY)
                        if ann is not None and node in ann.input_qspec_map:
                            ann.input_qspec_map[node] = SharedQuantizationSpec(node)
            if node.op == "call_function" and node.target in (torch.ops.aten.sigmoid.default,):
                ann = node.meta[Q_ANNOTATION_KEY]
                node.meta[Q_ANNOTATION_KEY] = QuantizationAnnotation(
                    input_qspec_map=ann.input_qspec_map, output_qspec=SIGMOID_OUT, _annotated=True)
        return model


def stream_steps(module, feats, states):
    """feats: [40, T] float; yields per-step probabilities, updates states."""
    out = []
    for i in range(0, feats.shape[1] - 2, 3):
        x = feats[:, i:i + 3].reshape(1, 40, 3, 1)
        p, *states = module(x, *states)
        out.append(p)
    return out, states


def export(net: MixedNet, calib: list, out: Path, input_range=(0.0, 26.0)):
    torch.set_grad_enabled(False)
    s = StreamingMixedNet(net.cpu().eval()).eval()
    example = (torch.zeros(1, 40, 3, 1), *zero_states())
    ep = torch.export.export(s, example, strict=True)
    prepared = prepare_pt2e(ep.module(), WakeQuantizer())
    lo, hi = input_range
    for f in calib:
        f = torch.as_tensor(f, dtype=torch.float32).clamp(lo, hi)
        stream_steps(prepared, f.T.contiguous(), zero_states())
    quantized = convert_pt2e(prepared)

    # Lower with int8 graph inputs and outputs: quantize the IO first, then
    # partition, so the program is a single delegate call with no CPU ops.
    edge = to_edge(torch.export.export(quantized, example, strict=True),
                   compile_config=EdgeCompileConfig(_check_ir_validity=False,
                                                    preserve_ops=[torch.ops.aten.linear.default]))
    n_io = 1 + len(STATE_CHANNELS)
    qin = QuantizeInputs(edge, list(range(n_io)))
    qout = QuantizeOutputs(edge, list(range(n_io)))
    edge = edge.transform([qin, qout])
    part = EspNNPartitioner(allow_cpu_fallback=False)
    edge = edge.transform([DuplicateDequantNodePass()]).to_backend(part)
    report = part.report
    et = edge.to_executorch(ExecutorchBackendConfig(
        memory_planning_pass=MemoryPlanningPass(alloc_graph_input=False, alloc_graph_output=False)))
    out.write_bytes(et.buffer)

    qparams = {"inputs": {i: [float(v[0]), int(v[1])] for i, v in qin.quant_args.items()},
               "outputs": {i: [float(v[0]), int(v[1])] for i, v in qout.dequant_args.items()}}
    plan = et.executorch_program.execution_plan[0]
    ops = sorted(f"{op.name}.{op.overload}" for op in plan.operators)
    return quantized, et, qparams, report, ops


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--ckpt", type=Path)
    ap.add_argument("--out", type=Path, default=Path("/tmp/proto.pte"))
    args = ap.parse_args()
    net = MixedNet()
    if args.ckpt:
        net.load_state_dict(torch.load(args.ckpt, map_location="cpu"))
    else:
        for m in net.modules():
            if isinstance(m, torch.nn.BatchNorm2d):
                m.running_mean.normal_(0, 0.1); m.running_var.uniform_(0.5, 1.5)
    rng = np.random.default_rng(0)
    calib = [rng.uniform(0, 20, size=(300, 40)) for _ in range(4)]
    q, et, qp, report, ops = export(net, calib, args.out)
    print("ops", ops)
    print("report", {k: v for k, v in report.items() if k != "nodes"} if isinstance(report, dict) else report)
    print(json.dumps(qp, indent=1))
    print("size", args.out.stat().st_size)
