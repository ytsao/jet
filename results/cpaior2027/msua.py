from itertools import combinations

def compute(o, n): 
    if o == 0: return 0
    # return round((o-n)/o*100,2)
    return n / o

JET_Mid_Input_Largest = [2.57, 7.55, 10.25, 2.20, 120.76]
JET_Mid_ReLU_Largest = [2.41, 1.88, 0, 0.53, 0]
JET_MsUA_Input_Largest_leaf = [2.82, 11.90, 8.80, 1.47, 44.10]
JET_MsUA_ReLU_Largest_leaf = [2.66, 1.91, 0.49, 0.52, 13.00]
JET_MsUA_Input_Largest_node = [2.71, 3.74, 8.93, 1.49, 43.79]
JET_MsUA_ReLU_Largest_node = [1.86, 1.31, 0.47, 0.50, 12.96]

JET_Mid_Input_ABT = [2.65, 8.40, 15.18, 1.76, 106.95]
JET_Mid_ReLU_ABT = [2.55, 4.19, 4.30, 0.80, 18.99]
JET_MsUA_Input_ABT_leaf = [2.92, 4.36, 13.68, 1.25, 44.04]
JET_MsUA_ReLU_ABT_leaf = [2.79, 1.04, 1.68, 0.61, 22.73]
JET_MsUA_Input_ABT_node = [2.84, 2.75, 13.68, 1.24, 43.93]
JET_MsUA_ReLU_ABT_node = [1.99, 0.96, 9.00, 0.61, 22.80]


Input_Largest = [JET_Mid_Input_Largest, JET_MsUA_Input_Largest_leaf, JET_MsUA_Input_Largest_node]
ReLU_Largest = [JET_Mid_ReLU_Largest, JET_MsUA_ReLU_Largest_leaf, JET_MsUA_ReLU_Largest_node]
Input_ABT = [JET_Mid_Input_ABT, JET_MsUA_Input_ABT_leaf, JET_MsUA_Input_ABT_node]
ReLU_ABT = [JET_Mid_ReLU_ABT, JET_MsUA_ReLU_ABT_leaf, JET_MsUA_ReLU_ABT_node]

names = ["Input-Largest", "ReLU-Largest", "Input-ABT", "ReLU-ABT"]
values = [Input_Largest, ReLU_Largest, Input_ABT, ReLU_ABT]
for name, value in zip(names, values):
    for old, new in combinations(value, 2):
        print("*" * 40)
        print(f"old = {old}")
        print(f"new = {new}")
        results = [compute(o, n) for o, n in zip(old, new)]
        print(results)
