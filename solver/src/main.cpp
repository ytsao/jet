// Copyright 2022 Pierre Talbot (turbo/src/turbo.cpp), reduced to the two GPU solvers of JET.

/** The entry point of the GPU solver of JET: `src/turbo.cpp` of Turbo (`nnv` branch) with only the
 * architectures used for neural network verification:
 *   * `-arch jet`: `jet::fbarebones_dive_and_solve` (`include/jet_dive_and_solve.hpp`);
 *   * `-arch fbarebones`: `fbarebones::fbarebones_dive_and_solve` (`include/fbarebones_dive_and_solve.hpp`).
 * The other architectures of Turbo (`cpu`, `gpu`, `barebones`, `hybrid`) are not part of this copy. */

#include <iostream>
#include <string>
#include "fbarebones_dive_and_solve.hpp"
#include "jet_dive_and_solve.hpp"
#ifdef JET_WITH_SCIP
#include "jet_scip.hpp"
#endif

using namespace battery;

int main(int argc, char** argv) {
#ifdef JET_WITH_SCIP
  /** `-under scip`: the SCIP workers are this executable started again with this flag (`jet_scip.hpp`). */
  if(argc >= 2 && std::string(argv[1]) == jet::scip_under::worker_flag()) {
    return jet::scip_under::worker_main();
  }
#endif
  try
  {
    Configuration<standard_allocator> config = parse_args(argc, argv);
    if(config.print_statistics) {
      printf("%%%%%%mzn-stat: command_line=\"");
      config.print_commandline(argv[0]);
      printf("\"\n");
    }
    if(config.arch == Arch::JET) {
      jet::fbarebones_dive_and_solve(config);
    }
    else if(config.arch == Arch::FBAREBONES) {
      fbarebones::fbarebones_dive_and_solve(config);
    }
    else {
      std::cerr << "This executable only provides `-arch jet` and `-arch fbarebones` "
                   "(the other architectures are in Turbo: https://github.com/ptal/turbo)." << std::endl;
      return EXIT_FAILURE;
    }
  }
  catch (std::exception &e)
  {
    std::cout.flush();
    std::cerr << "\n\tUnexpected exception:\n";
    std::cerr << "\t" << e.what() << std::endl;
    exit(EXIT_FAILURE);
  }
  return 0;
}
