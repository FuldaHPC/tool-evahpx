# Figures of "Behind the Task Abstraction: Visualizing How HPX Parcels Become MPI Messages"

Full-resolution versions of the EvaHPX screenshots in the paper. All runs were
recorded on the HPC cluster Otus (Paderborn University) with HPX 2.0.0 (commit
`ec3b59b1`), the MPI parcelport, and the measuring MPI of EvaHPX, with a
broadcast of 64 KiB.

| Figure | File | Content |
|---|---|---|
| 2 | [`otus_flat16_timeline.png`](otus_flat16_timeline.png) | One flat broadcast, 16 localities on 4 nodes, by locality, critical path in gold |
| 3 | [`otus_hier16_tree.png`](otus_hier16_tree.png) | Tree view of one hierarchical broadcast (arity 2), 16 localities on 4 nodes, critical path in gold |
| 4a | [`otus_tree3d_flat16.png`](otus_tree3d_flat16.png) | 3D view of the flat broadcast of Figure 2 |
| 4b | [`otus_tree3d_hier16.png`](otus_tree3d_hier16.png) | 3D view of the hierarchical broadcast of Figure 3 |
| 5 | [`otus_flat48_slow_timeline_short.png`](otus_flat48_slow_timeline_short.png) | Slow flat broadcast, 48 localities on 4 nodes, upper rows of the root |
