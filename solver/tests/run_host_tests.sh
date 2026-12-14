#!/bin/bash
# Builds and runs the host tests of the GPU solver of JET (no GPU needed), with the compiler and the flags
# written at the top of each test, and the copies of the Lattice Land libraries in third_party/.
#
# Usage (from anywhere):  solver/tests/run_host_tests.sh [build directory, default: build/host-tests]
#   SCIP=<install prefix of SCIP 10 with exact solving>  also builds scip_under_test and scip_race_test.
#   JOBS=<n>  number of parallel builds (default: nproc).
# Exit status: 0 when every test that was built passes.
set -u
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
solver="$(dirname "$here")"
root="$(dirname "$solver")"
tp="$root/third_party"
out="${1:-$root/build/host-tests}"
mkdir -p "$out"
INC="-I$solver/include -I$here -I$tp/cuda-battery/include -I$tp/lala-core/include -I$tp/lala-interval/include -I$tp/lala-power/include"

# name compiler flags (as written at the top of each test file)
TESTS=(
  "abs_search_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "abs_select_test g++ -O1 -DCUDA_THREADS_PER_BLOCK=256"
  "cand_grad_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "candidates_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "disjunct_schedule_test clang++ -O1 -pthread"
  "forward_only_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "jacobian_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "jet_affine_v2_test g++ -O1 -frounding-math"
  "jet_backward_test clang++ -O2 -frounding-math -pthread -DCUDA_THREADS_PER_BLOCK=256"
  "jet_symbolic_kernel_test clang++ -O2 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "jet_symbolic_test g++ -O1 -frounding-math"
  "leaf_check_test clang++ -O2 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "leaf_strict_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "relu_select_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "relu_split_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "scale_layer_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "sigmoid_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "sparse_layer_test clang++ -O2 -frounding-math -pthread -DCUDA_THREADS_PER_BLOCK=256"
  "uass_search_test clang++ -O1 -frounding-math -DCUDA_THREADS_PER_BLOCK=256"
  "uass_single_child_test g++ -O1"
)
if [ -n "${SCIP:-}" ]; then
  # As in the header of each test (the GMP headers, gmpxx.h, must be installed).
  SCIP_FLAGS="-I$SCIP/include -L$SCIP/lib -lscip -Wl,-rpath,$SCIP/lib"
  TESTS+=("scip_under_test clang++ -O2 -frounding-math -pthread -DJET_WITH_SCIP -DCUDA_THREADS_PER_BLOCK=256 $SCIP_FLAGS")
  TESTS+=("scip_race_test clang++ -O2 -frounding-math -pthread -DJET_WITH_SCIP -DCUDA_THREADS_PER_BLOCK=256 $SCIP_FLAGS")
fi

build() {
  local name cxx flags
  read -r name cxx flags <<< "$1"
  # The flags after the source file (libraries) are passed last.
  if $cxx -std=c++20 $INC "$here/$name.cpp" $flags -o "$out/$name" > "$out/$name.build.log" 2>&1; then
    echo "built  $name"
  else
    echo "BUILD FAILED $name (see $out/$name.build.log)"
  fi
}
export -f build
export INC here out
printf '%s\n' "${TESTS[@]}" | xargs -P "${JOBS:-$(nproc)}" -I{} bash -c 'build "$@"' _ {}

status=0
for t in "${TESTS[@]}"; do
  name="${t%% *}"
  [ -x "$out/$name" ] || { status=1; continue; }
  if (cd "$out" && "./$name" > "$name.log" 2>&1); then
    echo "PASS   $name"
  else
    echo "FAIL   $name (see $out/$name.log)"
    status=1
  fi
done
exit $status
