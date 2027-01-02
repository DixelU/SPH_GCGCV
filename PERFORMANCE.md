# SPH solver performance

The rotating cloud ran **5.1× faster** on an Intel Core Ultra 5 226V with
eight hardware threads. The measurements cover CPU simulation steps. They
exclude OpenGL, the display timer, startup particle generation and initial
tree construction.

## Running the benchmarks

Build the solution in Release x64 with the utility submodule initialized and
FreeGLUT installed for the static x64 vcpkg triplet. From a Visual Studio
Developer PowerShell with MSBuild and vcpkg integration available, run

```powershell
MSBuild.exe .\GasCloudGravCollapseVis.sln /m /p:Configuration=Release /p:Platform=x64
$sph = ".\x64\Release\GasCloudGravCollapseVis.exe"
& $sph --self-test
& $sph --benchmark-cloud 200000 12 1
& $sph --benchmark-cloud 20000 12 1
& $sph --benchmark-preparation 10000 5 2.5
& $sph --headless 10000 1
```

`--benchmark-cloud [candidates] [steps] [seed]` uses the viewer's rotating
cloud and adaptive timestep. Defaults are 200000, 1 and 1. The circular cut
rejects some candidates, so compare actual particle counts. Each step reports
preparation, force evaluation with integration, and the tree rebuild with
swap. Neighbor counts include both directions and self. The command fails
if it rejects a non-finite particle, ends empty or detects a non-finite state.

`--benchmark-preparation [particles] [steps] [radius]` uses a square lattice,
parallel preparation and serial integration with a fixed timestep. Set steps
to zero for preparation alone. The separate `--headless` stability check
uses a smaller cloud with different masses and energies.

## Measurements

Each entry is the median of three runs of the Release x64 build with MSVC
v145 and the project's existing floating-point settings. Times are mean
milliseconds per step within each run. Both cloud sizes used seed 1.

| Workload | Original (ms) | Optimized (ms) | Speedup |
| --- | ---: | ---: | ---: |
| 157,254 particles, steps 1–4 | 3,673.2 | 713.7 | 5.15× |
| 157,254 particles, steps 1–12 | 2,280.8 | 447.8 | 5.09× |
| 15,716 particles, steps 1–12 | 120.5 | 33.0 | 3.65× |
| 10,000 lattice particles, 5 steps, preparation plus serial iteration | 298.0 | 38.2 | 7.80× |

The baseline was commit `27399a9` with the cloud generator shared with a
timing harness. It dispatched the original subtree work to eight workers per
step, including their launch and join, and skipped the viewer's polling
delays. The optimized solver uses the standard parallel algorithms for its
independent blocks and subtrees. The lattice comparison uses the existing
benchmark in both builds.

The default cloud reached **98.3 million directed neighbor entries** on
step 2 as the smoothing radii grew. Peak process working set fell from
about 1,279 MiB to 866 MiB. By step 12 the optimized solver had about
4.2 million entries. The first few steps therefore cost much more than
later ones. Machine load and CPU power limits also affect elapsed time.

## Numerical checks

The original tree could round a child boundary inward and create an empty
leaf. In the large seeded run this caused a rejected state and a timestep of
`1e-10` on step 7. The first four steps give a comparison before that issue
affects the trajectory. The new builder uses the split coordinates directly.
A separate 50-step run kept all 157,254 particles with no rejected states.

The kernel, pressure law, smoothing-radius rule, CFL limits and Barnes–Hut
opening threshold are unchanged. The tree now reduces child masses in a
fixed order. Neighbor summation order and floating-point rounding also
changed, so long trajectories can differ. On x64 with AVX, eight targets
share a gravity traversal with independent opening decisions. Other CPUs
use scalar traversal. The self-tests compare both gravity paths against
the original opening rule, compare SPH fields with brute force, and check
that serial and parallel particle updates agree.
