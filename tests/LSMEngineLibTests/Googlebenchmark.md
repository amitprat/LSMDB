# LSMEngineLib Benchmarks

This document explains how Google Benchmark is wired into the project and how to build and run the benchmarks for the LSM engine.

## 1. Benchmark structure

Benchmarks live under:

- `tests/LSMEngineLibTests/src/Benchmarks.cpp`

The current suite includes:

- `BM_LSM_Put` – measures throughput of `table->put` (LSM write path) using a simple table schema.
- `BM_LSM_Get` – measures throughput of `table->get` after preloading a fixed number of keys.

Both benchmarks:

- Use `DatabaseEngine` / `Table` to exercise the full LSM engine stack.
- Use temporary data directories under `tests/trash/*` and clean them up.
- Are compiled into a standalone binary with `BENCHMARK_MAIN()`.

## 2. CMake integration

The benchmark target is defined in `tests/LSMEngineLibTests/CMakeLists.txt`:

```cmake
find_package(benchmark CONFIG QUIET)

# ... LSMEngineLibTests setup ...

if(benchmark_FOUND)
    add_executable(LSMEngineLibBenchmarks src/Benchmarks.cpp)
    target_link_libraries(LSMEngineLibBenchmarks PRIVATE LSMEngineLib benchmark::benchmark)
else()
    message(STATUS "Google Benchmark not found; LSMEngineLibBenchmarks will not be built.")
endif()
```

This means:

- If a CMake-configured installation of Google Benchmark is available, a `LSMEngineLibBenchmarks` executable is built.
- If not, CMake emits a status message and skips benchmark compilation.

## 3. Installing Google Benchmark (macOS/Homebrew)

On macOS with Homebrew, install Google Benchmark via:

```bash
brew install benchmark
```

This typically installs CMake config files under something like:

- `/opt/homebrew/lib/cmake/benchmark`

which allows `find_package(benchmark CONFIG QUIET)` to succeed.

## 4. Building the benchmarks

From the project root:

```bash
cd /Users/amitsingh/LSMDB/LSMEngineApp

cmake -S . -B cmake-build-debug
cmake --build cmake-build-debug -j4
```

Notes:

- If Google Benchmark is installed, CMake should no longer print `"Google Benchmark not found"` during configuration.
- If the build fails, fix core library/test build errors first; benchmarks are built alongside the normal targets.

## 5. Running the benchmarks

After a successful build, the benchmark binary lives in your build directory (e.g., `cmake-build-debug`):

```bash
cd /Users/amitsingh/LSMDB/LSMEngineApp/cmake-build-debug
./LSMEngineLibBenchmarks
```

This runs all benchmarks defined in `Benchmarks.cpp` and prints per-benchmark statistics.

### 5.1. Running specific benchmarks

Use `--benchmark_filter` to select benchmarks by name:

```bash
./LSMEngineLibBenchmarks --benchmark_filter=BM_LSM_Put
./LSMEngineLibBenchmarks --benchmark_filter=BM_LSM_Get
```

You can use a regex-like filter to run multiple:

```bash
./LSMEngineLibBenchmarks --benchmark_filter=BM_LSM_.*
```

### 5.2. Adjusting units and output

- Change time unit to microseconds:

  ```bash
  ./LSMEngineLibBenchmarks --benchmark_time_unit=us
  ```

- Show aggregate statistics only:

  ```bash
  ./LSMEngineLibBenchmarks --benchmark_report_aggregates_only=true
  ```

- Export results to JSON (for dashboards or CI):

  ```bash
  ./LSMEngineLibBenchmarks \
    --benchmark_out=bench_results.json \
    --benchmark_out_format=json
  ```

You can combine flags as needed, for example:

```bash
./LSMEngineLibBenchmarks \
  --benchmark_filter=BM_LSM_ \
  --benchmark_time_unit=us \
  --benchmark_report_aggregates_only=true
```

## 6. Extending the benchmark suite

To add more benchmarks, edit `tests/LSMEngineLibTests/src/Benchmarks.cpp` and follow the existing pattern:

```cpp
static void BM_LSM_RangeScan(benchmark::State &state)
{
    // setup: create DatabaseEngine, preload some data
    for (auto _ : state)
    {
        // perform the operation you want to measure, e.g., table->rangeScan(...)
    }
}

BENCHMARK(BM_LSM_RangeScan);
```

Rebuild the `LSMEngineLibBenchmarks` target, then rerun the binary to include the new benchmark.

