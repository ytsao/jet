import os
import torch 
from torch.utils.data import DataLoader 
from torchvision import datasets
from torchvision.transforms import ToTensor
import onnxruntime as ort


def _format_float(v: float) -> str:
    # Keep enough precision for bounds; VNNLib accepts scientific notation.
    return f"{float(v):.17g}"


def generate_spec(
    nn: str,
    idx: int,
    X: torch.Tensor,
    y: torch.Tensor,
    epsilon: float = 0.1,
    num_classes: int = 10,
    spec_dir: str | None = None,
):
    # Generate a VNNLib spec for an MNIST example.
    #
    # Input constraints encode an L_inf ball of radius `epsilon` around X,
    # while clamping to the valid pixel range [0, 1].
    #
    # Output constraints encode an adversarial property:
    #   exists i != y such that Y_i >= Y_y.

    if spec_dir is None:
        spec_dir = os.path.join(os.path.dirname(__file__), "vnnlib")
    os.makedirs(spec_dir, exist_ok=True)

    # Expect a single image: [1, 1, 28, 28]
    if X.dim() != 4 or X.shape[0] != 1:
        raise ValueError(f"Expected X to have shape [1, 1, 28, 28], got {tuple(X.shape)}")
    if X.shape[1] != 1 or X.shape[2] != 28 or X.shape[3] != 28:
        raise ValueError(f"Expected X to have shape [1, 1, 28, 28], got {tuple(X.shape)}")

    x_flat = X.detach().cpu().view(-1).to(torch.float32)
    num_inputs = x_flat.numel()

    y_int = int(y.item()) if isinstance(y, torch.Tensor) else int(y)
    if not (0 <= y_int < num_classes):
        raise ValueError(f"Expected y in [0, {num_classes - 1}], got {y_int}")

    lowers = torch.clamp(x_flat - epsilon, 0.0, 1.0)
    uppers = torch.clamp(x_flat + epsilon, 0.0, 1.0)

    nn_stem = os.path.splitext(os.path.basename(nn))[0]
    spec_path = os.path.join(spec_dir, f"{nn_stem}_{idx}.vnnlib")

    with open(spec_path, "w") as f:
        f.write(f"; MNIST: L_infty={_format_float(epsilon)} perturbation\n")
        f.write(f"; Unsafe if adversarial misclassification exists.\n")
        f.write(f"; Ground truth label: {y_int}\n\n")

        # Declare input variables.
        for i in range(num_inputs):
            f.write(f"(declare-const X_{i} Real)\n")
        f.write("\n")

        # Declare output variables.
        for i in range(num_classes):
            f.write(f"(declare-const Y_{i} Real)\n")
        f.write("\n")

        # Input constraints.
        f.write("; Input constraints (per-pixel):\n")
        for i in range(num_inputs):
            f.write(f"(assert (<= X_{i} {_format_float(uppers[i].item())}))\n")
            f.write(f"(assert (>= X_{i} {_format_float(lowers[i].item())}))\n")
        f.write("\n")

        # Output constraints.
        f.write("; Output constraints (adversarial misclassification exists):\n")
        f.write("(assert (or\n")
        for i in range(num_classes):
            if i == y_int:
                continue
            f.write(f"    (and (>= Y_{i} Y_{y_int}))\n")
        f.write("))\n")

    print(f"Saved vnnlib spec to: {spec_path}")

def main(epsilon: float = 0.1):
    return main_with_args(
        epsilon=epsilon,
        num_specs_per_model=0,
        max_examples_per_model=None,
        mnist_root="data",
        mnist_download=True,
    )


def main_with_args(
    epsilon: float,
    num_specs_per_model: int,
    max_examples_per_model: int | None,
    mnist_root: str,
    mnist_download: bool,
):
    batch_size = 1
    test_data = datasets.MNIST(
        root=mnist_root,
        train=False,
        download=mnist_download,
        transform=ToTensor(),
    )
    test_loader = DataLoader(test_data, batch_size=batch_size)

    onnx_paths = []
    onnx_paths.append(os.path.join("..", "Models", "ONNX", "wk17a_order_pattern_1_f64_adversary.onnx"))
    onnx_paths.append(os.path.join("..", "Models", "ONNX", "wk17a_order_pattern_2_f64_adversary.onnx"))
    onnx_paths.append(os.path.join("..", "Models", "ONNX", "wk17a_order_pattern_3_f64_adversary.onnx"))
    onnx_paths.append(os.path.join("..", "Models", "ONNX", "wk17a_order_adversary.onnx"))
    onnx_paths.append(os.path.join("..", "Models", "ONNX", "wk17a_32bit_adversary.onnx"))
    onnx_paths.append(os.path.join("..", "Models", "ONNX", "wk17a_64bit_adversary.onnx"))

    for onnx_path in onnx_paths:
        session = ort.InferenceSession(onnx_path, providers=["CPUExecutionProvider"])
        input_name = session.get_inputs()[0].name
        output_name = session.get_outputs()[0].name

        # statistics of the model
        correct = 0
        total = 0
        generated = 0

        # If a fixed per-model limit is requested, write to a run-specific folder
        # to reduce the chance of clobbering existing files.
        if num_specs_per_model > 0:
            run_spec_dir = os.path.join(os.path.dirname(__file__), f"vnnlib_num{num_specs_per_model}")
        else:
            run_spec_dir = os.path.join(os.path.dirname(__file__), "vnnlib")

        for X, y in test_loader:
            total += 1
            logits = session.run([output_name], {input_name: X.numpy()})[0]
            pred = torch.from_numpy(logits).argmax(dim=1)

            y_int = int(y.item())
            pred_int = int(pred.item())
            if pred_int == y_int:
                correct += 1
                if num_specs_per_model <= 0 or generated < num_specs_per_model:
                    generate_spec(
                        onnx_path,
                        generated + 1,
                        X,
                        y_int,
                        epsilon,
                        spec_dir=run_spec_dir,
                    )
                    generated += 1

            if num_specs_per_model > 0 and generated >= num_specs_per_model:
                break

            if max_examples_per_model is not None and total >= max_examples_per_model:
                break

        acc = (correct / total) if total > 0 else 0.0
        print(
            f"Model: {onnx_path}, scanned: {total}, correct: {correct}, generated specs: {generated}, accuracy(scanned): {acc}\n"
        )

if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser()
    parser.add_argument("--epsilon", type=float, default=0.1)
    # `<= 0` means "no per-model limit" (generate for all scanned correctly-classified MNIST examples).
    parser.add_argument("--num-specs-per-model", type=int, default=0)
    parser.add_argument(
        "--max-examples-per-model",
        type=int,
        default=None,
        help="Optional cap on scanned MNIST examples per ONNX model.",
    )
    parser.add_argument("--mnist-root", type=str, default="data")
    parser.add_argument("--mnist-download", action="store_true", help="Download MNIST if needed.")

    args = parser.parse_args()
    main_with_args(
        epsilon=args.epsilon,
        num_specs_per_model=args.num_specs_per_model,
        max_examples_per_model=args.max_examples_per_model,
        mnist_root=args.mnist_root,
        mnist_download=args.mnist_download,
    )