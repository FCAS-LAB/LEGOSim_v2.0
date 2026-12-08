# LEGOSim baseline benchmarks

Run the commands below from the artifact root. Prepare the Docker environment and
both simulator engines according to the root [README](../../../README.md).
Install the independent baseline and check its required source layout with:

```sh
./docker/run.sh ./baselines/legosim/install.sh --all --jobs 4
./docker/run.sh python3 baselines/legosim/verify.py
```

The baseline has independent application sources, API libraries, controller and
backend builds under `baselines/legosim/`. Its benchmark wrappers select these
components and source the baseline's `setup_env.sh` automatically.

## Application suite

The eight applications are MLP, DLRM, ResNet-50, MoE, BFS, BS, PageRank and PDE.
Their source directories use these names. Use matmul for a small application check.
List the available applications or run individual baseline smoke tests:

```sh
./docker/run.sh baselines/legosim/benchmark/run.sh --list
./docker/run.sh baselines/legosim/benchmark/matmul/run.sh --profile smoke
./docker/run.sh baselines/legosim/benchmark/MLP/run.sh --profile smoke
./docker/run.sh baselines/legosim/benchmark/BS/run.sh --profile smoke --gpu-count 4
```

## Artifact evaluation

Use the root evaluation driver to apply the same presets and deterministic inputs
to both engines. Select the baseline alone to collect its stage times, or select
both engines for the elapsed-time comparison:

```sh
./docker/run.sh ./evaluate.sh --variants legosim --repeat 3
./docker/run.sh ./evaluate.sh --variants legosim_v2 legosim --repeat 3
./docker/run.sh ./evaluate.sh --frontier-only --repeat 3
./evaluate.sh --dry-run
```

Use `--benchmarks NAME ...` to select applications. The fixed application settings
are in `artifact/evaluation/preset.json`; the root README lists each preset and its
runner options. Edit the shared preset when changing input sizes, graph placement,
message batching or communication patterns, and retain matching settings in both
engines.

The AE baseline executes compute 1, network 1 and compute 2. Collect total elapsed
time across all three stages. The runner selects the three-stage controller mode
and `--rounds 2`; use the recorded individual stage times for stage comparisons.

## Runner configuration

- `--profile smoke|legacy|ae`: choose small checks, repository settings or AE
  application settings. Use `evaluate.sh` to apply the complete fixed AE presets.
- `--load N`: set the AE input multiplier from 1 through 64.
- `--gpu-count N`: set the BS GPU count from 1 through 32.
- `--build-only`: compile the application before running a timed experiment.
- `--skip-build`: reuse the selected application's compiled binaries.
- `--timeout SECONDS`: set the per-run time limit.
- `--help`: display all options, including application-specific settings.

Build outputs are separated by application profile and AE load. BS additionally
separates binaries by GPU count. The runner generates `bench.yml` and stages the
required inputs in a new result directory. Use the generated configuration when
inspecting a run's topology and process arguments.

## Outputs and checks

Individual baseline runs write to
`artifact/results/benchmarks/legosim/<name>/<timestamp>-<id>/`. Retain:

- `metadata.json`: input hashes, selected parameters, source/binary hashes and CPU
  allocation;
- `summary.json`: elapsed time, stage timings and application checks;
- `bench.yml`, `run.log`, child logs and network bench/trace records;
- numerical input/output files and BS stage, worker and checksum records.

The comparison driver writes `manifest.json`, `comparison.json` and
`comparison.csv` under `artifact/results/evaluation/`. Compare identical inputs,
network parameters and CPU allocations, using repeated median times. Keep input
preparation and native reference checking outside the timed simulation interval.
The AE runner sets `POPNET_WIRE_TRACE=0` for both engines.
