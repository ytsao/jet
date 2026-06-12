import argparse
from typing import Any, Dict, List, Tuple

import onnx
import onnx.numpy_helper
import torch

MAX_DISTANCE: float = 1e-6
NUM_CLUSTERS: int = 3


def load_network(network_filename: str) -> onnx.ModelProto:
    return onnx.load(network_filename)


def tensor_from_initializer(initializer: onnx.TensorProto) -> torch.Tensor:
    return torch.from_numpy(onnx.numpy_helper.to_array(initializer))


def distance(a: torch.Tensor, b: torch.Tensor) -> float:
    if a.shape != b.shape:
        return float("inf")
    return float(torch.linalg.norm((a - b).view(-1).to(torch.float64)).item())


def flatten_source_vectors(tensor: torch.Tensor) -> torch.Tensor:
    if tensor.ndim < 2:
        return tensor.view(-1, 1)
    return tensor.reshape(tensor.shape[0], -1)


def unflatten_source_vectors(flattened: torch.Tensor, original_shape: torch.Size) -> torch.Tensor:
    if len(original_shape) < 2:
        return flattened.view(original_shape)
    return flattened.reshape(original_shape)


def kmeans(vectors: torch.Tensor, num_clusters: int, max_iters: int = 100, tol: float = 1e-4) -> Tuple[torch.Tensor, torch.Tensor]:
    n, _ = vectors.shape
    k = min(max(1, num_clusters), n)
    if k == 1:
        centroid = vectors.mean(dim=0, keepdim=True)
        labels = torch.zeros(n, dtype=torch.long, device=vectors.device)
        return labels, centroid

    generator = torch.Generator(device=vectors.device)
    generator.manual_seed(0)
    indices = torch.randperm(n, generator=generator, device=vectors.device)[:k]
    centroids = vectors[indices].clone()

    for _ in range(max_iters):
        distances = torch.cdist(vectors, centroids, p=2)
        labels = distances.argmin(dim=1)

        new_centroids = []
        for cluster_id in range(k):
            mask = labels == cluster_id
            if mask.any():
                new_centroids.append(vectors[mask].mean(dim=0))
            else:
                new_centroids.append(vectors[torch.randint(n, (1,), device=vectors.device)].squeeze(0))
        new_centroids = torch.stack(new_centroids, dim=0)

        if torch.norm(new_centroids - centroids) < tol:
            centroids = new_centroids
            break
        centroids = new_centroids

    distances = torch.cdist(vectors, centroids, p=2)
    labels = distances.argmin(dim=1)
    return labels, centroids


def print_network(network: onnx.ModelProto) -> None:
    graph = network.graph
    print(f"Model IR version: {network.ir_version}")
    print(f"Graph name: {graph.name}")
    print(f"Inputs: {len(graph.input)}")
    print(f"Outputs: {len(graph.output)}")
    print(f"Nodes: {len(graph.node)}")
    print(f"Initializers: {len(graph.initializer)}")

    if graph.initializer:
        print("Initializers:")
        for initializer in graph.initializer:
            tensor = tensor_from_initializer(initializer)
            print(
                f"  - {initializer.name}: shape={tuple(initializer.dims)}, dtype={tensor.dtype}, "
                f"size={tensor.numel()}, first_values={tensor.flatten()[:3].tolist()}"
            )

    if graph.node:
        print("Nodes:")
        for idx, node in enumerate(graph.node, start=1):
            inputs = ", ".join(node.input)
            outputs = ", ".join(node.output)
            print(f"  {idx}. {node.op_type}({inputs}) -> ({outputs})")


def merge(network: onnx.ModelProto, num_clusters: int, debug: bool = False) -> Dict[str, Dict[int, Dict[int, Dict[str, Any]]]]:
    initializers = network.graph.initializer
    if not initializers:
        return {}

    merged_clusters: Dict[str, Dict[int, Dict[int, Dict[str, Any]]]] = {}
    for initializer in initializers:
        tensor = tensor_from_initializer(initializer)
        if tensor.ndim < 2 or tensor.shape[1] <= 1:
            continue

        merged_tensor = tensor.to(torch.float64).clone()
        source_map: Dict[int, Dict[int, Dict[str, Any]]] = {}

        for source_idx in range(tensor.shape[0]):
            original_source = tensor[source_idx].flatten().to(torch.float64)
            if original_source.numel() == 0:
                continue

            # cluster scalars of this source neuron's outgoing weights
            labels, centroids = kmeans(original_source.view(-1, 1), min(num_clusters, original_source.numel()))
            unique_labels = labels.unique(sorted=True).tolist()
            if len(unique_labels) <= 1:
                continue

            # build merged source weights from centroids
            merged_source = centroids[labels].view(original_source.shape)
            merged_tensor[source_idx] = merged_source.view_as(merged_tensor[source_idx])

            cluster_map: Dict[int, Dict[str, Any]] = {}
            for cluster_id in unique_labels:
                mask = labels == cluster_id
                indices = [int(idx) for idx in mask.nonzero(as_tuple=True)[0].tolist()]

                orig_vals = original_source[mask]
                merged_vals = merged_source[mask]

                orig_min = float(orig_vals.min().item())
                orig_max = float(orig_vals.max().item())
                merged_min = float(merged_vals.min().item())
                merged_max = float(merged_vals.max().item())

                cluster_map[int(cluster_id)] = {
                    "indices": indices,
                    "size": len(indices),
                    "orig_mean": float(orig_vals.mean().item()),
                    "orig_std": float(orig_vals.std(unbiased=False).item()),
                    "orig_min": orig_min,
                    "orig_max": orig_max,
                    "orig_range": orig_max - orig_min,
                    "merged_mean": float(merged_vals.mean().item()),
                    "merged_std": float(merged_vals.std(unbiased=False).item()),
                    "merged_min": merged_min,
                    "merged_max": merged_max,
                    "merged_range": merged_max - merged_min,
                    "max_abs_diff": float(torch.max(torch.abs(orig_vals - merged_vals)).item()),
                    "mean_abs_diff": float(torch.mean(torch.abs(orig_vals - merged_vals)).item()),
                }

            source_map[source_idx] = cluster_map
        
        if source_map:
            initializer.CopyFrom(
                onnx.numpy_helper.from_array(merged_tensor.to(tensor.dtype).cpu().numpy(), name=initializer.name)
            )
            merged_clusters[initializer.name] = source_map
    return merged_clusters


def check_accuracy(network: onnx.ModelProto, originals: Dict[str, torch.Tensor]) -> bool:
    for initializer in network.graph.initializer:
        name = initializer.name
        original = originals.get(name)
        if original is None:
            continue
        merged_tensor = tensor_from_initializer(initializer)
        diff = distance(original, merged_tensor)
        if diff > MAX_DISTANCE:
            print(f"Accuracy check failed for '{name}': diff={diff}")
            return False
    return True


def execute(network: onnx.ModelProto, num_clusters: int, debug: bool = False) -> None:
    print_network(network)

    originals = {
        initializer.name: tensor_from_initializer(initializer)
        for initializer in network.graph.initializer
    }

    merged_clusters = merge(network, num_clusters, debug=debug)
    if merged_clusters:
        print("\nMerged initializer clusters:")
        for initializer_name, source_map in merged_clusters.items():
            print(f"  initializer={initializer_name}")
            for source_idx, cluster_map in source_map.items():
                print(f"    source={source_idx}")
                for cluster_id, info in cluster_map.items():
                    if debug:
                        print(
                            f"      cluster {cluster_id}: size={info['size']}, "
                            f"orig_mean={info['orig_mean']:.6g}, orig_std={info['orig_std']:.6g}, "
                            f"orig_min={info['orig_min']:.6g}, orig_max={info['orig_max']:.6g}, "
                            f"orig_range={info['orig_range']:.6g}, "
                            f"merged_mean={info['merged_mean']:.6g}, merged_std={info['merged_std']:.6g}, "
                            f"merged_min={info['merged_min']:.6g}, merged_max={info['merged_max']:.6g}, "
                            f"merged_range={info['merged_range']:.6g}, indices={info['indices']}"
                        )
                    else:
                        # Show merged stats by default
                        print(
                            f"      cluster {cluster_id}: size={info['size']}, "
                            f"merged_mean={info['merged_mean']:.6g}, merged_std={info['merged_std']:.6g}, "
                            f"merged_min={info['merged_min']:.6g}, merged_max={info['merged_max']:.6g}, "
                            f"merged_range={info['merged_range']:.6g}, indices={info['indices']}"
                        )
    else:
        print("\nNo mergeable initializer clusters found.")

    accuracy_ok = check_accuracy(network, originals)
    print(f"\nParameter preservation within MAX_DISTANCE ({MAX_DISTANCE}): {accuracy_ok}")


def main(network_filename: str, num_clusters: int, debug: bool = False) -> None:
    network = load_network(network_filename)
    execute(network, num_clusters, debug=debug)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Inspect and cluster ONNX network initializers.")
    parser.add_argument(
        "--network_filename",
        "-n",
        required=True,
        help="Path to an ONNX model file",
    )
    parser.add_argument(
        "--num_clusters",
        "-c",
        type=int,
        default=NUM_CLUSTERS,
        help="Number of clusters to use for each source-neuron outgoing-weight grouping",
    )
    parser.add_argument(
        "--debug",
        action="store_true",
        help="Print original and merged cluster statistics for debugging",
    )
    args = parser.parse_args()
    main(args.network_filename, args.num_clusters, debug=args.debug)
