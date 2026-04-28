import torch
import torch.nn as nn
import torch.onnx
from tensordict.nn.distributions import NormalParamExtractor

# 1. initialize model architecture
model = nn.Sequential(
    nn.Linear(in_features=50, out_features=512, bias=True),
    nn.ReLU(),
    nn.Linear(in_features=512, out_features=512, bias=True),
    nn.ReLU(),
    nn.Linear(in_features=512, out_features=4, bias=True),
    # NormalParamExtractor("biased_softplus")
) 

# 2. load .pth weights
state_dict = torch.load("./models/pth/validation_test_model_v0.1.pth", map_location="cpu", weights_only=True)
# Extract the nested state dict if it exists
if "policy_module_actor_state_dict" in state_dict:
    state_dict = state_dict["policy_module_actor_state_dict"]

# Remove "module." prefixes/patterns from keys (happens when model was saved with DataParallel)
new_state_dict = {}
for key, value in state_dict.items():
    # Strip all "module." patterns from the key
    new_key = key.replace("module.0.module.", "")
    new_state_dict[new_key] = value
state_dict = new_state_dict
model.load_state_dict(state_dict)
model.eval()

# 3. prepare and import same dimensional input i.e., (batch_size=1, channels=3, height=224, width=224)
dummy_input = torch.randn(1, 1, 1, 50)

# 4. export as onnx file
torch.onnx.export(
    model, 
    dummy_input, 
    "./models/onnx/validation_test_model_v0.1.onnx", 
    export_params=True,      # store trained weights and biases
    input_names=['input'],   # the name of input node
    output_names=['output'], # the name of output node 
)
print("Finished!")

