<p align="center"><img src="gui/assets/logo.png" alt="EvaHPX" width="260"></p>

# EvaHPX

EvaHPX shows what happens inside an [HPX](https://github.com/TheHPXProject/hpx) program and in the MPI messages below it,
on **one timeline**: when HPX prepares a parcel, when MPI sends and receives it, when HPX picks it up and runs the action.
Collectives (broadcast ...) are grouped, drawn as a tree and analysed along their critical path. Since version 0.0.6 it also shows what
the **worker threads** of HPX did.

<p align="center"><img src="screenshots/flat_broadcast_by_locality.png" alt="One flat broadcast, by locality" width="900"></p>

*One broadcast of 16 localities on 4 nodes: green = MPI send, red = MPI receive, blue frame = time in MPI, the rest is HPX.*

<p align="center"><img src="screenshots/3d_tree_flat_broadcast_8_nodes.png" alt="A flat broadcast of 64 localities on 8 nodes, in 3D" width="900"></p>

*The tree in 3D: a flat broadcast of 64 localities on 8 nodes. Every node of the cluster is a glass cube with its localities inside (the first node bottom left), green lines are sends, red lines are receives (each can be switched off). L#0 on compute-00 sent to all others, so it is green and all others are red. Other views colour the localities by who sent or received the most, or by when the data arrived. Click a cube to look at it; the critical path is shown in gold.*

<p align="center"><img src="screenshots/cholesky_load_owner.png" alt="Worker threads of a Cholesky decomposition" width="900"></p>

*New in 0.0.6, the worker threads: a Cholesky decomposition on 64 threads. One row is one worker thread, a bar is a task, the colour is its name.
The strip on top shows how many threads are busy. The panel on the right says what stands out, here that some threads do twice the work of others.*

## Why EvaHPX?

EvaHPX is the little brother of **EduMPI Suite**: [EduMPI](https://github.com/AnnaLena77/EduMPI) (an Open MPI that records
MPI communication), EduStore (its database, a folder in the EduMPI repo) and the
[EduMPI GUI](https://github.com/AnnaLena77/EduMPI_GUI).

In [HPX](https://github.com/TheHPXProject/hpx) you do not write sends and receives: HPX packs a remote call into a *parcel* and
sends it for you, over TCP, LCI or MPI. That is convenient, but when a program gets slow, it is hard to say whether the time is
lost in HPX (waiting, scheduling, preparing the parcel) or in the transport below it (the MPI send, the receive).

[HPX's Tracy integration](https://v4xsh.dev/blog/gsoc-2026-hpx-tracy/) (Google Summer of Code 2026) shows tasks, threads and the parcels of each locality, but not the MPI messages below them. EduMPI shows the MPI messages,
but knows nothing about parcels. **EvaHPX puts both on one timeline**: for every parcel you see what HPX did and what MPI did.
With the optional task data you also see which task ran on which worker thread, and why threads were idle.

## Download

Ready-made viewer (version 0.0.6), built by the workflows on the branch `deploy`:

| System | File |
|---|---|
| Linux | [`EvaHPX_0.0.6-x86_64.AppImage`](https://github.com/FuldaHPC/tool-evahpx/releases/download/v0.0.6/EvaHPX_0.0.6-x86_64.AppImage): make it executable (`chmod +x`), then start it |
| macOS | [`EvaHPX_0.0.6.dmg`](https://github.com/FuldaHPC/tool-evahpx/releases/download/v0.0.6/EvaHPX_0.0.6.dmg): the app is not signed, see the note below |
| Windows | [`EvaHPX_0.0.6-windows.zip`](https://github.com/FuldaHPC/tool-evahpx/releases/download/v0.0.6/EvaHPX_0.0.6-windows.zip): unpack, start `evahpx.exe` |
| Example run files | [`EvaHPX_0.0.6_examples.zip`](https://github.com/FuldaHPC/tool-evahpx/releases/download/v0.0.6/EvaHPX_0.0.6_examples.zip), also built into the app: *File > Examples* |
| Measuring MPI (source) | [`evahpx_mpi_data-5.0.11rc1-evahpx1.tar.gz`](https://github.com/FuldaHPC/tool-evahpx/releases/download/v0.0.6/evahpx_mpi_data-5.0.11rc1-evahpx1.tar.gz) and its [`.sha256`](https://github.com/FuldaHPC/tool-evahpx/releases/download/v0.0.6/evahpx_mpi_data-5.0.11rc1-evahpx1.tar.gz.sha256): Open MPI 5.0.11rc1 with the EduMPI hooks, to trace your own program. `scripts/install-mpi.sh` downloads and builds it for you |

All releases: <https://github.com/FuldaHPC/tool-evahpx/releases>. What changed: [release notes of 0.0.6](docs/release-notes/0.0.6.md). The three viewer downloads also contain the examples.

**macOS: the first start.** The app is not signed with an Apple certificate, so macOS blocks it once (it is not damaged):

- macOS 14 and older: right click on `EvaHPX.app` > *Open* > *Open*.
- macOS 15 and newer: double click the app once (it is blocked), then *System Settings > Privacy & Security*, scroll down
  to the message about EvaHPX and click *Open Anyway*.
- Or in the Terminal: `xattr -dr com.apple.quarantine /Applications/EvaHPX.app`.

Copy `EvaHPX.app` from the dmg to *Applications* first. This is needed only once.

## The parts

| Folder | What it is |
|---|---|
| [`gui/`](gui/) | The viewer (Qt 6). Opens a run file and shows the timeline. Runs on macOS, Linux and Windows. [Details and a tour of the window](gui/README.md) |
| [`scripts/`](scripts/) | `install-mpi.sh` (measuring MPI), `install-hpx.sh` (patched HPX), `evahpx-run` (run a program, get `run.csv`, with `--tasks` also the worker threads) and `evahpx-merge`. Tested on a Linux cluster with Slurm. [What works and what is missing](scripts/README.md) |
| [`examples/`](examples/) | Ready-made run files to try the viewer |
| [`sample-app/`](sample-app/) | A small HPX program (one collective, flat or hierarchical) to try the whole chain; the examples were made with it |
| [`docs/`](docs/) | **[Trace an HPX program: install, run, look at the result](docs/tracing_guide.md)**, formats of the run file, the task file and the raw logs, HPX install notes, the measuring MPI as a tarball |

## Quick start

1. **Try it:** download the viewer (see above) and start it: the start screen lists the built-in examples, every HPX collective
   flat and as a tree on 16 to 64 localities. Or open a file from `examples/`.
2. **Measure your own program** (Linux, tested on a cluster with Slurm and Open MPI; the complete description with all options,
   a Slurm script and troubleshooting is the **[tracing guide](docs/tracing_guide.md)**):
   1. Measuring MPI, from the tarball of the release: `scripts/install-mpi.sh --prefix ~/evahpx_mpi` ([how it is built and updated](docs/mpi_tarball.md)).
   2. Patched HPX: `scripts/install-hpx.sh --mpi-prefix ~/evahpx_mpi --prefix ~/evahpx_hpx` ([details](docs/install.md)).
   3. Build your program against that HPX (the sample in [`sample-app/`](sample-app/) shows how).
   4. Run: `scripts/evahpx-run --mpi ~/evahpx_mpi --hpx ~/evahpx_hpx --out my_run -- mpirun -np 16 ./app ...`, then open
      `my_run/run.csv` with EvaHPX ([details](scripts/README.md)).
   5. Optional, for the worker threads: build the HPX with `--with-task-trace` and run with `evahpx-run --tasks`
      ([details](docs/tracing_guide.md#worker-threads-optional)).

**Status (2026-12-25):** the viewer is released (0.0.6). The whole chain from a program to `run.csv` was tested on one
cluster (4 nodes, 16 localities, all HPX collectives, flat and hierarchical), the recording of the worker threads on up to 4 nodes with 64 localities; macOS as a measuring system and runs without Slurm
are not tested yet.

**Next step:** EvaHPX should work with a normal HPX release, without a patch. The parts that HPX needs for it are proposed as pull requests
([#8977](https://github.com/TheHPXProject/hpx/pull/8977), [#8979](https://github.com/TheHPXProject/hpx/pull/8979)). Until they are in a
release, the patched HPX of `scripts/install-hpx.sh` is needed.

## Overhead

Measuring is not free, so use it to *understand* a run, not to time it. The numbers are for HPX broadcasts and nothing else, which is a worst case:

- **The measuring MPI** adds about 9 % (flat) and 7 % (hierarchical) to a broadcast of 64 KiB, compared with stock Open MPI (4 localities on one node).
- **The parcel log** hardly changes the median, **the task log** makes a few broadcasts much slower. Measured with the patched HPX and the measuring MPI,
  48 localities with 4 threads each on one node, 5 runs per case:

| Time per broadcast, median (mean) | No HPX log | Parcel log | Parcel log and task log |
|---|---|---|---|
| 64 KiB, flat | 885 µs (886 µs) | 880 µs (896 µs) | 880 µs (896 µs) |
| 64 KiB, hierarchical | 147 µs (150 µs) | 139 µs (149 µs) | 145 µs (207 µs) |
| 8 B | 33 µs (33 µs) | 33 µs (37 µs) | 34 µs (79 µs) |

With the task log, about 2 % of the small and of the hierarchical broadcasts took longer than 2 ms. So record the worker threads only when you need them,
and do not take a single slow broadcast in such a run as a property of the program.

## Screenshots

| Hierarchical broadcast | Tree of the broadcast |
|---|---|
| <img src="screenshots/hierarchical_broadcast_by_locality.png" width="440"> | <img src="screenshots/hierarchical_broadcast_tree.png" width="440"> |
| **3D tree: who sent the most (64 localities on 8 nodes)** | **3D tree: look at one locality** |
| <img src="screenshots/3d_tree_max_send_64_localities.png" width="440"> | <img src="screenshots/3d_tree_focus_on_locality.png" width="440"> |
| **Matrix: who sent to whom** | **By locality, with busy worker threads on top of every lane** |
| <img src="screenshots/matrix_hierarchical_broadcast.png" width="440"> | <img src="screenshots/hierarchical_broadcast_threads_busy.png" width="440"> |

## Licence

BSD-3-Clause, see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
EvaHPX is part of the Edu* tools for visualising parallel programs, like EduMPI.
