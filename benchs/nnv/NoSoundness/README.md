## No Soundness in the Real World: On the Challenges of the Verification of Deployed Neural Networks [(ICML 2025)](https://icml.cc/virtual/2025/poster/44704)

## Abstract
The ultimate goal of verification is to guarantee the safety of deployed neural networks. Here, we claim that all the state-of-the-art verifiers we are aware of fail to reach this goal. Our key insight is that theoretical soundness (bounding the full-precision output while computing with floating point) does not imply practical soundness (bounding the floating point output in a potentially stochastic environment). We prove this observation for the approaches that are currently used to achieve provable theoretical soundness, such as interval analysis and its variants. We also argue that achieving practical soundness is significantly harder computationally. We support our claims empirically as well by evaluating several well-known verification methods. To mislead the verifiers, we create adversarial networks that detect and exploit features of the deployment environment, such as the order and precision of floating point operations. We demonstrate that all the tested verifiers are vulnerable to our new deployment-specific attacks, which proves that they are not practically sound.

## Models
You can access our models in the following formats:
* [`mat`](https://github.com/szasza1/no_soundness/tree/master/Models/MAT)
* [`onnx`](https://github.com/szasza1/no_soundness/tree/master/Models/ONNX)
* [`pth`](https://github.com/szasza1/no_soundness/tree/master/Models/PTH)

## Scripts
- Julia
    - `wk17_attach_backdoor.jl`: The code that integrates the backdoor networks into the base model.
    - `test_order_adv_nets_f64.jl`: The code that evaluates our expression tree detector-based backdoor networks in different environments.
    - `test_prec_adv_nets.jl`: The code that evaluates our numerical precision detector-based backdoor networks in different environments.
    - `read_wk17a`: The code that loads the networks in Julia Flux format.

- Python
    - `save_models_to_onnx.py`: The code that exports the `.pth` files to `.onnx` files.
    - `save_models_to_pth.py`: The code that exports the `.mat` files to `.pth` files.
    - `test_order_adv_nets_f64.py` / `test_prec_adv_nets.py`: Similar interpretation to the Julia counterpart.


## Verifier Results
This folder contains the results of the verification process, organized by the name of the verifier. The output filenames indicate the type of backdoor and include some verifier-specific details (for example, in `BetaCROWN`).

The filename `order-bias` corresponds to a backdoored network from ([Zombori et al., 2021](https://openreview.net/forum?id=4IwieFS44l)).
## Citation

```
@inproceedings{nosoundness2025,
    title={No Soundness in the Real World: On the Challenges of the Verification of Deployed Neural Networks},
    author={Attila Sz{\'a}sz and Bal{\'a}zs B{\'a}nhelyi and M{\'a}rk Jelasity},
    booktitle={International Conference on Machine Learning (ICML)},
    year={2025},
    url={https://arxiv.org/abs/2506.01054}
}

@inproceedings{zombori2021fooling,
    title={Fooling a Complete Neural Network Verifier},
    author={D{\'a}niel Zombori and Bal{\'a}zs B{\'a}nhelyi and Tibor Csendes and Istv{\'a}n Megyeri and M{\'a}rk Jelasity},
    booktitle={International Conference on Learning Representations (ICLR)},
    year={2021},
    url={https://openreview.net/forum?id=4IwieFS44l}
}

```
