# Scripts

What exists and what does not yet (2026-12-25). Everything was tested on Linux clusters (Open MPI, UCX, Slurm), not on macOS.

| Script | State |
|---|---|
| `install-hpx.sh` | Done and tested on a Linux cluster: downloads HPX at the pinned commit, applies `../patches/hpx-ec3b59b1.patch` (parcel log), builds and installs it against a given MPI. With `--with-task-trace` it also adds the task log (`../patches/hpx-task-trace-ec3b59b1.patch`) for the worker threads. See [../docs/install.md](../docs/install.md). Not tested on macOS. |
| `install-mpi.sh` | Checks the checksum of the measuring MPI tarball, builds it from the unpacked archive, installs it and runs a small test (4 ranks, files read back). The measuring MPI is the branch `eduhpx_mpi_data` of the EduMPI repository (database-free, writes `eduhpx.mpi.<rank>.bin`, format in [../docs/mpi_log_format.md](../docs/mpi_log_format.md)). The tarball is part of the release of EvaHPX (`--tarball FILE` if you already have it). See [../docs/mpi_tarball.md](../docs/mpi_tarball.md). Linux only, not tested on macOS. |
| `evahpx-run` | Done, tested on 4 nodes (Slurm): sets the environment, measures the clock offsets between nodes, starts the program, makes `run.csv`. With `--tasks` it also records the worker threads and makes `tasks.csv`. One command, see below. |
| `evahpx-merge` | Done (called by `evahpx-run`, can be used alone): raw logs of HPX and MPI to the run file. Reads the logs of the measuring MPI and of [EduMPI_measurement](https://github.com/AnnaLena77/EduMPI_measurement) ([../docs/run_file_format.md](../docs/run_file_format.md)). Python, standard library only. |
| `evahpx-tasks` | Done (called by `evahpx-run --tasks`, can be used alone): task logs of HPX to `tasks.csv` ([../docs/task_file_format.md](../docs/task_file_format.md)). Python, standard library only. |

## One command

    evahpx-run --mpi $HOME/evahpx_mpi --hpx $HOME/evahpx_hpx --out my_run -- \
        mpirun -np 16 ./my_hpx_app --hpx:ini=hpx.parcel.mpi.enable=1

The program runs with the measuring MPI and the patched HPX, and `my_run/run.csv` comes out; open it with EvaHPX.
`--out` must be on a file system that all nodes see. In a Slurm job with several nodes the clock offsets are measured
automatically (outside Slurm, or with `--no-clock`, no offsets are measured, which is fine on one node). Tested: a flat and a hierarchical broadcast of 20 repetitions, 16 localities on 4 nodes, about 20 seconds;
99.6 % and 99.8 % of the parcels were matched to MPI messages, and the viewer opens the result.

Known cost of the measurement (broadcasts only, a worst case): the measuring MPI adds about 9 % (flat) and 7 % (hierarchical) to stock Open MPI. The parcel log
hardly changes the median, the task log (`--tasks`) makes a few broadcasts much slower. Numbers: *Overhead* in the [README](../README.md#overhead).

A step-by-step description from the installs to the first trace: [../docs/tracing_guide.md](../docs/tracing_guide.md).
