// Copyright 2026 Yi-Nung Tsao
//
// Host-only stubs of the CUDA runtime, so that the host code of Turbo runs without a GPU.
// Managed memory is plain host memory; launching a kernel aborts (the tests never launch one).
#include <cstdio>
#include <cstdlib>
#include <cstddef>
extern "C" {
typedef int cudaError_t;
struct dim3s { unsigned x, y, z; };
cudaError_t cudaMallocManaged(void** p, size_t n, unsigned) { *p = std::calloc(1, n ? n : 1); return *p ? 0 : 2; }
cudaError_t cudaFree(void* p) { std::free(p); return 0; }
const char* cudaGetErrorString(cudaError_t) { return "stub"; }
cudaError_t cudaDeviceSynchronize() { return 0; }
cudaError_t cudaDeviceSetLimit(int, size_t) { return 0; }
cudaError_t cudaDeviceGetAttribute(int* v, int, int) { *v = 1; return 0; }
cudaError_t cudaEventCreateWithFlags(void**, unsigned) { return 0; }
cudaError_t cudaEventQuery(void*) { return 0; }
cudaError_t cudaEventRecord(void*, void*) { return 0; }
cudaError_t cudaFuncGetAttributes(void*, const void*) { return 0; }
cudaError_t cudaFuncSetAttribute(const void*, int, int) { return 0; }
cudaError_t cudaGetDeviceProperties_v2(void*, int) { return 0; }
cudaError_t cudaOccupancyMaxActiveBlocksPerMultiprocessorWithFlags(int* n, const void*, int, size_t, unsigned) { *n = 1; return 0; }
cudaError_t cudaLaunchKernel(const void*, dim3s, dim3s, void**, size_t, void*) { std::fprintf(stderr, "stub: kernel launch\n"); std::abort(); }
unsigned __cudaPushCallConfiguration(dim3s, dim3s, size_t, void*) { return 0; }
cudaError_t __cudaPopCallConfiguration(dim3s*, dim3s*, size_t*, void*) { return 0; }
}
