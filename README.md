# LEGOSim v2.0 Artifact Evaluation

This artifact contains the LEGOSim v2.0 frontier-based synchronization framework, hierarchical
GM synchronization, Sniper, GPGPU-Sim, popnet, eight application workloads, and an
independent LEGOSim baseline. Docker provides the compiler and CUDA environment;
the simulated GPUs do not require a physical GPU.

## Experiments and entry points

| Paper result | Experiment | Entry point |
|---|---|---|
| Figure 10, simulation-time comparison | LEGOSim v2.0 versus LEGOSim across eight workloads | `./evaluate.sh` |
| Section VI-D1; Figure 11 (single-GM MLP) | Single-stage execution versus three-stage replay | `./evaluate.sh --frontier-only` |
| Figure 12 | Static hierarchical domains versus single-GM LEGOSim v2.0 | `./evaluate.sh --benchmarks ResNet-50 MoE BFS PageRank` |
| Section VI-E2; Figure 14(a) | Execution on 1, 2, 4, and 8 machines | `benchmark/distributed/run.sh` |
| Section VI-E3; Figure 14(b) | Profiling-window and rebuilding-period sensitivity | `benchmark/phase_locality/run.sh --sweep` |

Run the Figure 10 workflow to collect elapsed times, traffic records and target
cycles for LEGOSim v2.0 and LEGOSim. Use the generated comparison files to calculate
the total simulation-time reduction.

All commands below start at the artifact root unless specified otherwise. Run
comparisons sequentially on the same reserved CPU set. Keep input, application
parameters, CPU allocation and backend configurations identical across engines.
Compile and prepare inputs before measuring simulator execution.

## Get the source

Clone the GitHub repository with all six pinned submodules:

```sh
git clone --recurse-submodules https://github.com/l00n9/LEGOSim_v2.0.git
cd LEGOSim_v2.0
```

For an existing checkout, initialize its dependencies before building:

```sh
git submodule update --init --recursive
```

| Submodule | Pinned upstream commit |
|---|---|
| `snipersim` | `b58797c3993148174c7de23a18f71fc22e92340f` |
| `gpgpu-sim` | `90ec3399763d7c8512cfe7dc193473086c38ca38` |
| `popnet_chiplet` | `b81012b35a704be9e3a0e6a2e1e7b74a2c8a1c88` |
| `interchiplet/thirdparty/CLI11` | `4ecbdd83e51eb49d1e4e99bea7c55e36c0426d34` |
| `interchiplet/thirdparty/spdlog` | `c3aed4b68373955e1cc94307683d44dca1515d2b` |
| `interchiplet/thirdparty/yaml-cpp` | `1d8ca1f35eb3a9c9142462b28282a848e5d29a91` |

The installer applies the three backend integration patches and verifies the
resulting source hashes against `.changed_files/*.json`. Keep the recorded upstream
commits when updating the parent repository; maintain integration changes through
`interchiplet/patch/*.diff` and their inventories. Applied patches appear as local
changes inside the backend submodules. The three library submodules use their
pinned upstream sources directly.

Alternatively, extract the AE source archive and enter its top-level directory.
It supplies expanded dependencies with the backend integration patches already
applied. Keep `baselines/legosim` as the included independent source snapshot.

## Hardware and software

Use an x86-64 Linux machine capable of running Intel Pin, with at least 32 logical
CPUs and 64 GB RAM recommended for the full application suite. Allow 100 GB of free
disk for Docker layers, two backend builds, SDK downloads and logs; retain more
space for repeated large experiments. Smaller CPU-only protocol tests need fewer
resources. A physical GPU, NVIDIA driver, and `--gpus` Docker option are unnecessary.
Physical multi-server experiments use up to eight reachable Linux hosts with the
same software and paths; localhost and isolated-container launchers are also included.

The reference host container runtime is **Docker Engine 29.1.3 with Docker CLI
29.1.3**, used for artifact validation. These host versions are separate from the
Ubuntu version inside the image.

The Dockerfile uses Ubuntu 18.04, CUDA toolkit 11.3.1, GCC/G++ 7.5, Python 2.7 and
Python 3.6, CMake 3.27.9, GNU Make, Boost, ZeroMQ and cppzmq headers, zlib, bzip2,
SQLite, libelf, flex and bison. Python 2 is used by Sniper tools. The AE drivers use
Python 3. No external dataset, model checkpoint or PyTorch installation is needed.
The supplied deterministic generators create matching inputs for both engines.
Building the Docker environment from its Dockerfile requires Internet access for
base images and packages. Loading the supplied image archive avoids these downloads;
backend SDK downloads may still require Internet access during simulator installation.

## Installation with Docker

Choose either the supplied image archive or a Dockerfile build to prepare the
Docker environment.

To use the packaged image directly, load `chiplet-sim-u1804.tar` and assign the
default tag expected by the launch scripts. Replace `/path/to` with the directory
containing the image archive:

```sh
docker load --input /path/to/chiplet-sim-u1804.tar
docker tag chiplet-sim:u1804 legosim-v2-artifact:u1804
```

The archive loads the image as `chiplet-sim:u1804`. This option skips
`./docker/build.sh` and does not require building a Dockerfile. Alternatively,
build the environment from the supplied Dockerfile:

```sh
./docker/build.sh
```

After either option, build LEGOSim v2.0 and the independent baseline inside the
container. The image provides the build environment; simulator sources are built
from this artifact:

```sh
./docker/run.sh bash -c './install.sh --all --jobs 4'
./docker/run.sh bash -c './baselines/legosim/install.sh --all --jobs 4'
./docker/run.sh python3 baselines/legosim/verify.py
```

Docker configuration:

- `LEGOSIM_V2_IMAGE`: image tag used by the build and launch scripts; default
  `legosim-v2-artifact:u1804`. Use the same value for building and running.
- `--build-arg LEGOSIM_V2_BASE_IMAGE=chiplet-sim:u1804`: select an existing local
  CUDA/Ubuntu image as the base when running `./docker/build.sh`.
- `LEGOSIM_V2_CPUSET=0-31`: restrict container execution to the selected host CPU IDs.
  For example, `LEGOSIM_V2_CPUSET=0-31 ./docker/run.sh ./evaluate.sh`.
  Choose available IDs and keep the allocation identical across compared modes.

For an interactive shell:

```sh
./docker/run.sh
source setup_env.sh
```

The launcher bind-mounts this checkout at `/workspace/sim` and writes results back
to the host as the calling user. It does not embed a private checkout or require
Docker-in-Docker. Build and run in the same container environment. Run the isolated
multi-container launcher on the host, where Docker is available.

## Installation from source

**We recommend compiling simulator and benchmark sources inside the supplied
Docker container.** This uses the same compiler, CUDA toolkit and dependencies as
the AE environment. Prepare the image as described in Installation with Docker,
then enter the container from the artifact root:

```sh
./docker/run.sh
source setup_env.sh
./install.sh --all --jobs 4
./baselines/legosim/install.sh --all --jobs 4
python3 baselines/legosim/verify.py
```

For a native build outside Docker, prepare an equivalent host environment:

- OS: Ubuntu 18.04.
- CUDA: development toolkit 11.3 for GPGPU-Sim compilation.
- CMake: version 3.27.9 on `PATH`; Ubuntu 18.04's system version is too old.
- Other dependencies: use the package list in `docker/Dockerfile`.

Then run the following commands on the host:

```sh
source setup_env.sh
./install.sh --all --deps --jobs 4
./baselines/legosim/install.sh --all --jobs 4
python3 baselines/legosim/verify.py
```

Installer options:

- `--all`: build all supported simulator backends and the distributed controller.
- `--simulators LIST`: select comma-separated backends from `interchiplet`,
  `popnet`, `sniper`, and `gpgpu-sim`. The controller is always built.
- `--distributed`: also build the optional distributed controller.
- `--jobs N`: number of parallel build jobs; this does not set simulation workers.
- `--deps`: install host prerequisites with apt; may require sudo. The supplied
  Docker environment already provides the build dependencies.
- `--dry-run`: print the selected installation commands without building.

Examples of selecting components:

```sh
./install.sh --simulators interchiplet,popnet --jobs 4
./install.sh --simulators sniper,gpgpu-sim --jobs 4
./install.sh --distributed --simulators interchiplet,popnet --jobs 4
./install.sh --all --dry-run
```

CUDA is unnecessary when selecting only the controller and popnet. The baseline
has its own `install.sh`, controller, API library and backends; do not replace them
with LEGOSim v2.0 binaries. Source `setup_env.sh` from the appropriate engine's root.
The common benchmark runner switches roots automatically.

The source archive includes populated dependencies and integrated backend changes.
For a Git checkout, `install.sh` initializes required submodules, checks the pinned
backend versions, applies integration patches when needed, and verifies their
source hashes. After dependency initialization, `./apply_patch.sh` performs the
same idempotent patch checks explicitly; use `--backend popnet_chiplet` to select
one backend. Maintainers can regenerate patches and `.changed_files` inventories
with `./patch.sh`.

## Quick checks

After installing LEGOSim v2.0's controller and popnet:

```sh
./docker/run.sh python3 tests/ae/run.py
./docker/run.sh python3 tests/ae/test_evaluation.py
```

These check GM frontiers and event delivery, static-domain ownership, shared-link
and credit contention, serial/parallel network behavior and end-to-end protocol
execution. After installing all backends, a small application run is:

```sh
./docker/run.sh benchmark/matmul/run.sh --profile smoke --sync tree --workers 1
```

The command components are:

- `./docker/run.sh`: run the following command inside the configured Docker image,
  with this artifact mounted at `/workspace/sim`.
- `benchmark/matmul/run.sh`: select the matmul application; its topology has one CPU
  simlet and three GPU simlets on a 2x2 Mesh, plus popnet.
- `--profile smoke`: select the small functional-test build/configuration. This
  application profile is separate from runtime communication profiling.
- `--sync tree`: enable dynamic communication profiling, tree construction and
  periodic rebuilding. The tree can fall back to a single GM based on locality.
- `--workers 1`: use the serial router-computation path within popnet. This does
  not restrict the number of GM threads, simlets or container CPUs.

Common application runner options:

- `--profile smoke|legacy|ae`: select small checks, repository-scale settings or
  the AE application profile. Use `evaluate.sh` for the complete fixed AE presets.
- `--build-only`: build the application without launching a simulation.
- `--skip-build`: reuse the application's existing binaries.
- `--dry-run`: print the planned command without running the simulation.
- `--help`: list supported options and their defaults.

Small checks are separate from the fixed AE configurations below.

## Eight application benchmarks

`artifact/evaluation/preset.json` is the single source of the submitted AE
configuration. It fixes the same application/input parameters for both engines.
Simlet counts include CPU, GPU and native accelerator services, excluding popnet.

| Name accepted by `evaluate.sh` | Source directory | Simlets | Selected configuration | LEGOSim v2.0 execution |
|---|---|---:|---|---|
| MLP | `benchmark/MLP` | 20 | load 4 | Dynamic tree, shared network |
| DLRM | `benchmark/DLRM` | 25 | load 1 | Dynamic tree, shared network |
| ResNet-50 | `benchmark/ResNet-50` | 30 | batch 32 per lane; segmented direct transfers | 5 static domains |
| MoE | `benchmark/MoE` | 28 | load 16; direct transfers; microbatch 8 | 4 static domains |
| BFS | `benchmark/BFS` | 28 | load 16; four local queries | 4 static domains |
| PageRank | `benchmark/PageRank` | 26 | load 1; 30 updates; 12 GPUs per community | 2 static domains |
| PDE | `benchmark/PDE` | 26 | load 12; colored halo exchange; swapped buffers | Dynamic tree, shared network |
| BS | `benchmark/BS` | 21 | load 2; tree broadcast | Dynamic tree, shared network |

Launch all application comparisons, or select individual workloads:

```sh
./docker/run.sh ./evaluate.sh --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks MLP --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks DLRM --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks ResNet-50 --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks MoE --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks BFS --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks PageRank --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks PDE --repeat 3
./docker/run.sh ./evaluate.sh --benchmarks BS --repeat 3
```

By default each benchmark executes selected LEGOSim v2.0, single-GM LEGOSim v2.0
(`flat`) and LEGOSim, rotating their order across repetitions. The driver builds
each engine's application before timing and does not automatically change workload sizes.

Evaluation driver options:

- `--frontier-only`: select the VI-D1 single-GM MLP comparison (`flat` versus
  `legosim`), using the unchanged MLP application preset.
- `--benchmarks NAME ...`: select applications from the table; the default is all eight.
- `--variants legosim_v2 legosim`: select the overall comparison.
- `--variants legosim_v2 flat`: select the synchronization-tree ablation.
- `--repeat N`: repetitions per selected mode; default 3. Reports use median times.
- `--timeout SECONDS`: per-run time limit; default 14400 seconds (four hours).
- `--jobs N`: parallel application build jobs; default 4.
- `--skip-build`: reuse compiled applications.
- `--output PATH`: choose the evaluation output directory.
- `--dry-run`: print complete generated commands without launching experiments.

For example:

```sh
./evaluate.sh --dry-run
```

Individual application runs generally take tens of minutes to hours. Reserve several days
for three full sequential repetitions of all three modes, depending on CPU resources.
Installation usually requires roughly 1--3 hours, depending on download/build speed.

For direct application customization, use its runner, for example:

```sh
benchmark/PageRank/run_ae.sh --sync static
benchmark/PageRank/run_ae.sh --sync flat
benchmark/PageRank/run_ae.sh --engine legosim
benchmark/MoE/run.sh --profile ae --load 16 --moe-transport direct \
  --moe-locality domains --moe-microbatch 8 --sync static --workers 1 --timeout 14400
```

Direct application options:

- `--engine legosim_v2`: select LEGOSim v2.0; this is the default.
- `--engine legosim`: select the independent baseline. It always executes exactly
  **compute 1, network 1, compute 2**, regardless of convergence after these stages.
- `--load N`: AE workload multiplier; range 1..64. Keep the value identical across engines.
- `--timeout SECONDS`: per-run time limit; the common application runner defaults
  to 600 seconds, while `evaluate.sh` supplies 14400 seconds.

Direct runners default to small input settings; use `evaluate.sh` to select all
parameters in the table consistently.

## Single-GM MLP comparison: Section VI-D1 / Figure 11

Use MLP to isolate single-stage frontier synchronization from hierarchical-domain
benefits. The packaged experiment uses the fixed MLP preset (20 simlets, load 4):

```sh
./docker/run.sh ./evaluate.sh --frontier-only --repeat 3
```

This is equivalent to selecting `--benchmarks MLP --variants flat legosim`.
The two compared modes are:

- `flat`: LEGOSim v2.0 with one GM and one popnet, using single-stage execution.
- `legosim`: the same application and input, with exactly compute 1, network 1,
  compute 2; all three stages contribute to the baseline total time.

The driver checks the reported GM count and every logged GM generation. A flat
run must remain at one GM; a missing count or multiple GMs causes a failed run.
To also check the weak-locality fallback with dynamic profiling enabled, run:

```sh
./docker/run.sh ./evaluate.sh --benchmarks MLP \
  --variants legosim_v2 flat legosim --repeat 3
```

The MLP dynamic-tree mode is subject to the same single-GM check. Compare the
selected and flat elapsed times to separate profiling overhead from replay
elimination. All modes use the same workload and inputs.

`comparison.csv` reports:

- `single_gm_reduction_percent`: `100 * (1 - flat_time / legosim_three_stage_time)`.
- `single_gm_verified` and `maximum_observed_gm_nodes`: evidence for a single-GM run.
- `legosim_compute1_seconds`, `legosim_network_seconds`, `legosim_compute2_seconds`:
  median durations of the individual baseline stages.
- `reduction_percent`: selected LEGOSim v2.0 mode versus the complete baseline;
  for `--frontier-only`, the selected mode is `flat`.

Use the MLP row of `target.csv` as the paper reference for the overall comparison.
Read the three baseline stage durations and the single-GM elapsed time from
`comparison.csv`. To customize the workload, edit its application settings in
`preset.json` and keep the same settings and generated inputs for both engines.

## Enabling and disabling the synchronization tree

The common runner accepts four LEGOSim v2.0 modes:

| Option | Meaning |
|---|---|
| `--sync tree` | Runtime profiling, hierarchical construction and periodic rebuilding; one physical network clock/event queue |
| `--sync flat` | Tree infrastructure configured as one GM; the single-GM ablation |
| `--sync off` | Disable tree infrastructure; retain frontier-based LEGOSim v2.0 execution |
| `--sync static` | Explicit, resource-disjoint domains; independent GM/controller and popnet process, queue and clock per domain |

For static execution, declare non-overlapping router rectangles and keep each
fixed XY route inside its owner's rectangle. Assign all communicating endpoints
and their network resources to that domain. Use shared-network dynamic execution
for cross-domain traffic, shared memory or special protocols. The static launcher
starts the declared domains concurrently and collects their outputs; use dynamic
mode when profiling and periodic rebuilding are required.

Dynamic mode retains the shared physical network and supports changing communication
patterns. Network worker settings are independent of the number of GM nodes:

- `--workers 1`: serial router computation within each popnet instance.
- `--workers N` with N greater than 1: parallelize router computation within a
  network cycle; these workers do not create independent domain clocks.
- Static mode requires `--workers 1` per popnet, with parallelism across popnet
  processes rather than within each process.

For manually prepared YAML, dynamic tree flags belong to the controller CLI:

```sh
interchiplet/bin/interchiplet custom/bench.yml --sync-tree \
  --sync-tree-profile-window 40000 --sync-tree-phase-cycles 400000 \
  --sync-tree-fanout 2 --sync-tree-locality-threshold 0.5 --noi-workers 1
```

Controller options in the example:

- `--sync-tree`: enable the dynamic synchronization tree; omit it to disable the tree.
- `--sync-tree-profile-window 40000`: collect communication samples during the first
  40000 target cycles of each synchronization phase.
- `--sync-tree-phase-cycles 400000`: synchronization phase length and rebuilding
  interval; the tree is rebuilt at most once per phase.
- `--sync-tree-fanout 2`: control tree branching and leaf grouping. A value of 4096
  forces a single GM for the supplied application sizes.
- `--sync-tree-locality-threshold 0.5`: fall back to one GM when the candidate
  top-level cut ratio is at least this threshold; insufficient coverage also
  triggers the conservative fallback.
- `--noi-workers 1`: controller-level equivalent of the common runner's `--workers 1`.

Profiling windows and rebuilding periods are target simulation cycles, not host
elapsed time. The common application runner exposes the corresponding shorter
names `--profile-window`, `--phase-cycles`, `--fanout`, and `--locality-threshold`.

## Multi-server experiment: Section VI-E2 / Figure 14(a)

Build with `./install.sh --distributed --simulators interchiplet,popnet` (included
in `--all`). A localhost check uses isolated per-machine working directories:

```sh
benchmark/distributed/run.sh --machines 2 --timing-first --bytes 2097152
benchmark/distributed/run.sh --machines 8
```

Select MLP to exercise Sniper, GPU simlets, DSA and popnet:

```sh
source setup_env.sh
make -C benchmark/MLP PROFILE=ae AE_LOAD=1 -j4
benchmark/distributed/run.sh --workload mlp --profile ae --machines 2 --timeout 14400
```

For physical hosts, install the artifact at the same absolute path on each host.
Generate the shared configuration using reachable host addresses:

```sh
benchmark/distributed/run.sh --workload mlp --profile ae --machines 2 \
  --hosts 192.168.1.10 192.168.1.11 --prepare-only \
  --output artifact/results/e2-hosts
```

Distributed launcher options:

- `--machines N`: number of machines; supported values are 1, 2, 4 and 8.
- `--workload protocol|mlp`: select the native protocol check or MLP application.
- `--profile smoke|ae`: select the MLP application profile.
- `--hosts ADDRESS ...`: reachable host addresses, one per machine.
- `--prepare-only`: generate configuration and launch commands without starting participants.
- `--output PATH`: directory for generated configuration and experiment outputs.
- `--timing-first`: exercise the timing-before-payload API ordering in the protocol check.
- `--bytes N`: protocol-check payload size in bytes.
- `--timeout SECONDS`: launcher time limit; default 180 seconds. Increase it for MLP.
- `--base-port N`: base command port; default 25000.

Distribute the generated directory and `bench.yml` to the same path on each host.
Inside each host/container, source `setup_env.sh` at the artifact root, then execute
that machine's `command` from its `cwd`, as recorded in `launch.json`. Start all
machines; READY/START provides startup coordination. With Docker use a common
container path and host networking (`--network host`) or equivalent published
ports. With the default base port, allow:

- Command port for machine `i`: `25000+i`.
- Data port for machine `i`: `26000+2000*i`.

Here `i` is the machine ID; `--base-port` changes the base used by the launcher.
Keep all ports reachable between participants. Stop all participants if one host fails.

The coordinator runs the shared GM/NoI timing path; functional data moves through
ZeroMQ TCP inboxes and ordered flow spools. Repeat with 1, 2, 4 and 8 machines to collect
total time and `sync_time_machine_N.csv`. Per-command intervals can overlap and
must not be summed as an exclusive synchronization-overhead percentage.

For separate TCP namespaces on one Docker host, run the following **on the host**:

```sh
python3 benchmark/distributed/run_containers.py --machines 2 --image legosim-v2-artifact:u1804
```

The container launcher gives each machine a private writable working directory.

## Synchronization-parameter sensitivity: Section VI-E3 / Figure 14(b)

`phase_locality` uses 16 native C++ simlets on a 4x4 Mesh. Forty application
locality phases alternate between four 2x2 quadrants and four rows, with 40
communication rounds per 400k-cycle phase. Successive matchings reveal the
communication graph. The first four rounds use 4 KiB messages; subsequent rounds
use 64 KiB messages. All sweep points execute the same generated traffic.
The default workload contains 25,600 packets over 16 million target cycles,
with approximately 1.42 GiB of simulated payload.
Adjust `--phases` to scale total communication while keeping per-phase traffic,
window sizes and rebuilding periods unchanged. With the six-logical-CPU
allocation illustrated below,
individual configurations take approximately 1–3 minutes. A sweep contains nine
distinct configurations; `--repeat 3` executes 27 runs. Allow roughly an hour
for the full three-repeat sweep on the reference host; elapsed time depends on
the host and CPU allocation.

```sh
./docker/run.sh benchmark/phase_locality/run.sh --sweep --workers 1 --repeat 3
```

For a short functional check with the same per-phase workload:

```sh
./docker/run.sh benchmark/phase_locality/run.sh --phases 2
```

The default `quiescent` execution uses the existing controller and popnet binaries:

- The coordinator supplies observed WRITE records from each profiling window to
  the production C++ `HierSyncTree` partitioner.
- A usable partition must define exclusive router rectangles that contain every
  route under fixed XY routing. Each accepted leaf runs its own GM/controller,
  popnet process, event queue and clock. Unresolved or cross-leaf traffic uses one
  shared network. Router, buffer and link competition is never split across copies.
- Queues drain before a network configuration changes. Simlet clocks are carried
  forward to the maximum completion time at that barrier; a restarted network
  cannot move behind packets completed by an earlier configuration.
- Current routes are validated before execution intervals are combined. A changed
  locality phase retains its next profiling boundary. When a mapping remains
  valid, additional profiles are collected and published at drained boundaries,
  without repeatedly restarting the same mapping within that application phase.
- Both the shared network and leaf networks use the same predeclared-member GM
  path. Profiling is owned by the coordinator, avoiding a second implicit
  profiling schedule inside the controllers.
- This experiment enables `LEGOSIM_V2_NOI_CANONICAL_EVENTS=1`: at equal timestamps,
  injection, wire and credit events precede router computation. This makes network
  timing independent of unrelated same-time queue entries. Other application
  runners retain their default event ordering.
- This experiment also enables `LEGOSIM_V2_BRIDGE_CLOEXEC=1` to close unrelated
  bridge pipe descriptors when a backend starts. This avoids delaying EOF until
  another backend exits; synchronization commands and packet timestamps are unchanged.

Run network reconfiguration at drained application barriers. The coordinator
preserves completed simlet clocks when installing the next domain configuration.
Measure elapsed time across process launch, profiling, synchronization, network
execution and shutdown, using the generated per-configuration summaries.

Sensitivity options:

- `--execution quiescent|shared`: use independent subnets at safe barriers
  (default), or the original dynamic tree over one shared network clock.
- `--sweep`: run both predefined parameter sweeps.
- `--profile-window N`: profiling window in target cycles for a single case.
- `--phase-cycles N`: rebuilding period in target cycles for a single case.
- `--workers N ...`: workers per popnet; quiescent execution requires `1`.
  Multiple router workers can be evaluated with `--execution shared`.
- `--repeat N`: repetitions per case; default 1, with 3 recommended for reporting.
  The sweep order is shuffled reproducibly between repetitions.
- `--phases N`: number of application locality phases; default 40.
  Use `--phases 2` for a short functional check.
- `--rounds N`: communication rounds per application phase; default 40.
- `--app-phase-cycles N`: application locality-phase duration; default 400000.
  This independently determines when the communication pattern changes.
- `--bytes N`: bulk-message size; default 65536 bytes.
- `--warmup-rounds N`: initial small-message rounds per phase; default 4.
- `--warmup-bytes N`: small-message size; default 4096 bytes.
- `--matching-rounds N`: rounds before changing the matching; default 1.
- `--network-cpus LIST`: optional comma-separated logical CPUs for popnet processes;
  independent networks are assigned to these CPUs in a fixed round-robin order.
- `--control-cpus LIST`: optional comma-separated logical CPUs for controllers and
  native simlets. Use a separate set to reduce scheduling interference.
- `--force-shared`: in quiescent mode, use one physical network with the same
  scheduling policy, for a reference comparison.
- `--timeout N`: timeout in seconds for each controller execution; default 180.
- `--output PATH`: a new directory for this invocation's results.

The predefined sweeps and normalization are:

- Windows 10k/20k/40k/80k/160k at rebuilding period 400k, relative to window 40k.
- Periods 100k/200k/400k/800k/1600k at window 80k, relative to period 400k.
- Figure 14(b) normalizes each series by its own maximum elapsed time. This differs
  from the reference-setting ratios in the paper's text.
- `summary.json` retains individual measurements, packet/delivery checks, target
  cycles, source hashes, profiles and execution domains. `experiment.json` records
  arguments, executable hashes and CPU affinity. `comparison.csv` and
  `comparison.json` compare measured medians with the paper references; CSV ratios
  and percentages use two decimal places.

Use an otherwise idle CPU set and keep it fixed across the sweep. For example,
choose six available logical CPUs, assigning four to networks and two to control:

```sh
LEGOSIM_V2_CPUSET=0-5 ./docker/run.sh benchmark/phase_locality/run.sh \
  --sweep --workers 1 --repeat 3 --network-cpus 0,1,2,3 --control-cpus 4,5
```

Replace these CPU numbers with CPUs available on your host. The default command
also works without explicit pinning; CPU allocation affects the measured ratios.
Retain the default 400k-cycle application phases when using the paper's sweep
axes. Use `--phases` to change the workload duration without changing these axes.

The original shared-clock path is available separately:

```sh
./docker/run.sh benchmark/phase_locality/run.sh --execution shared \
  --sweep --workers 1 4 --repeat 3 --phases 8 --bytes 4096
./docker/run.sh python3 tests/ae/test_phase_epochs.py
```

The epoch regression checks timely partition installation, exact packet sizes and
delivery, and equal shared/subnet completion records and final target cycles.
Use distinct result directories when changing workload size or execution mode.

## Outputs and comparison metrics

New files are written under `artifact/results/`. Application runs retain:

* `metadata.json`: commands, seeded input hashes, sources, binaries, CPU affinity
  and backend configurations;
* `summary.json`: measured wall time, application checks and LEGOSim stage timing;
* `bench.yml`, process logs, packet records and target-cycle reports;
* `sync_tree_profile.txt` and `noi_parallel_stats.txt`; static runs additionally
  retain `domain-N/` and `static_domains_summary.json` with independent clocks.

`evaluate.sh` writes its `manifest.json`, `comparison.json` and `comparison.csv`
under `artifact/results/evaluation/<timestamp>/`. Overall reduction is
`100*(1 - LEGOSIM_V2_time/LEGOSim_three_stage_time)`; tree reduction is
`100*(1 - selected_LEGOSIM_V2_time/single_GM_LEGOSIM_V2_time)`. The comparison uses medians and
checks input, output, packet, hardware and per-engine runtime identity. Preserve
per-run data when reporting results and compare repeated measurements on the
same machine allocation.

The evaluation directory contains the launch code, configuration and paper references:

- `artifact/evaluation/run.py`: application comparison driver, also invoked by `evaluate.sh`.
- `artifact/evaluation/static_domain.py`: launcher for independent static GM/network domains.
- `artifact/evaluation/preset.json`: fixed application sizes, layouts and synchronization settings.
- `artifact/evaluation/target.csv`: paper's overall elapsed-time comparison for the eight applications.
- `artifact/evaluation/tree_target.csv`: per-application normalized runtime from Figure 12.
- `artifact/evaluation/distributed_target.csv`: machine counts, time and synchronization overhead in Figure 14(a).
- `artifact/evaluation/sensitivity_target.csv`: parameter values and both normalization conventions for Figure 14(b).

The columns in `target.csv` are:

- `benchmark`: application name.
- `communication_locality`: strong or weak communication locality.
- `legosim_three_stage_seconds`: total baseline elapsed time for compute 1, network 1 and compute 2.
- `legosim_v2_total_seconds`: total LEGOSim v2.0 elapsed time, including synchronization and network simulation.
- `time_reduction_percent`: `100 * (1 - legosim_v2_total_seconds / legosim_three_stage_seconds)`.
- `speedup_ratio`: `legosim_three_stage_seconds / legosim_v2_total_seconds`.

Reference files and normalization:

- `tree_target.csv`: use `single_gm_normalized_runtime` and
  `hierarchical_normalized_runtime` to compare the Figure 12 modes. The remaining
  columns supply the displayed reduction and rounding interval in percentage points.
- `distributed_target.csv`: use machine count, total simulation time in seconds,
  synchronization overhead in percent, and ratios relative to one machine for
  Figure 14(a).
- `sensitivity_target.csv`: use `figure_normalized_runtime` for normalization by
  the maximum of each Figure 14(b) sweep. Use `runtime_relative_to_reference_setting`
  and the final two cycle columns for normalization relative to window 40k/period
  400k or window 80k/period 400k.
- `target.csv`: use total LEGOSim v2.0 time and all three LEGOSim stages when
  calculating overall reduction and speedup.
- Format CSV percentages, speedups and normalized ratios to two decimal places
  after calculation. Use the measured JSON files when full precision is needed.

Run `python3 baselines/legosim/verify.py` to check the required baseline source
layout. Run `python3 tests/ae/run.py` for controller, network and execution checks.
Use the generated experiment summaries to collect new measurements and the
reference CSVs for the corresponding paper values and units.

## Experiment customization

For supplied applications, change `artifact/evaluation/preset.json` or use
`benchmark/<name>/run.sh --help`. Keep both engines' inputs and application settings
identical. Application-specific controls include:

- `--load N`: AE workload multiplier shared by both engines.
- BS: `--gpu-count N` selects 1..32 GPU workers; `--bs-broadcast serial|tree`
  selects the payload distribution pattern.
- ResNet-50: `--resnet-batch N` selects images per lane; `--resnet-layout shared|domains`
  selects placement; `--resnet-route relay|direct` selects the transfer path;
  `--resnet-packet-images N` selects 1..16 images per pipeline message.
- MoE: `--moe-transport dram|direct` selects shared-DRAM or direct transfers;
  `--moe-locality global|domains` selects placement; `--moe-microbatch N` sets tokens
  per GPU per streaming wave for direct transport (0 uses the whole local chunk).
- BFS: `--bfs-layout global|domains` selects global placement or four local queries.
- PageRank: `--graph-placement` and `--graph-community-gpus` select placement and
  input-graph community size; `--graph-iterations` defaults to the AE value of 30.
- PDE: `--pde-halo legacy|colored` selects neighbor exchange scheduling;
  `--pde-buffers legacy|swap` selects Jacobi buffer management.
- `--progress-period N` and `--gpu-progress-period N`: modeled-cycle reporting
  intervals for LEGOSim v2.0 simlets; the latter overrides the GPU interval.

These settings control real simulated work. Use `--help` for allowed combinations.
The source mappings are in `benchmark/common/run.py`, build rules in
`benchmark/common/build.mk`, and reference checks in `benchmark/common/validate.cpp`.
Use deterministic input generation and retain input/output fingerprints.

To add an application:

1. Create `benchmark/mybench/` using matmul's Makefile and CPU/CUDA sources as a
   starting point. Include `apis_c.h` for CPU calls and `apis_cu.h` for GPU calls.
   CPU code uses `InterChiplet::sendMessage` / `receiveMessage`; CUDA host code
   uses the corresponding global functions declared in `apis_cu.h`. Match endpoint
   coordinates, byte counts and per-flow order.
2. Compile against the selected engine's API and GPU runtime. Source its root
   `setup_env.sh` before building. Put matching baseline application sources under
   `baselines/legosim/benchmark/mybench/` when comparing engines.
3. Define YAML `phase1` simlets and one `phase2` NoI with `is_noi: true` for LEGOSim v2.0.
   Each process specifies `cmd`, `args`, `log`, `is_to_stdout`, `clock_rate`, and
   optionally GPU `pre_copy` files. Existing generated `bench.yml` files show the
   complete format. Native protocol simlets use `sync_protocol.h` and explicitly
   report progress; Sniper/GPGPU-Sim hooks report modeled execution progress.
4. Set popnet's input/output paths relative to its child working directory:
   `../noi_bench.txt` and `../noi_trace.txt` for LEGOSim v2.0. Run your YAML directly with
   `interchiplet/bin/interchiplet`, with or without the tree flags above. For
   LEGOSim use its own controller and `--ae-three-stage -t 2`.
5. Add an independent correctness reference and byte/packet checks. To use the
   common runner, register the name, build targets, topology, deterministic input
   preparation and validation in `benchmark/common/run.py`; then add its preset.
   For static mode declare each simlet's `chiplet` and `domain` plus exclusive
   `static_domains[].routers=[x0,y0,x1,y1]` rectangles. Every route must remain
   inside its owner. Use dynamic shared-network execution for cross-domain flows.

For customized distributed YAML, pass `--config PATH` to the distributed launcher.
Generated JSON is valid YAML; non-JSON custom YAML additionally needs Python PyYAML.

## Source package

The distributed archive includes simulator sources, populated dependencies,
integrated backend patches, the independent LEGOSim baseline, this guide,
application presets and paper reference tables. Generated builds, SDK caches,
raw historical runs and Git history are excluded.

Extraction does not require submodule downloads for included source dependencies;
backend SDK downloads remain part of installation. Backend licenses remain in
their source trees; downloaded SDKs retain their own license terms.
