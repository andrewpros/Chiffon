# How it works

[日本語](HowItWorks.md) | English

Chiffon runs as a Mesh Deformer and computes cloth vertices with compute shaders. The solver is based on XPBD.

## Preprocessing

The editor does this automatically.

1. Merge vertices that are split at UV seams and similar places
2. Reduce the number of simulated vertices by collapsing edges or remeshing
3. Build the constraints that connect vertices

The rendered mesh keeps all of its vertices. Vertices that are not simulated follow the simulated cloth.

### Reduction methods

You can choose one for each swing.

- **Collapse Edges (default):** removes vertices by collapsing edges
- **Remesh:** after collapsing edges, rebuilds the parts that benefit as an even, coarser mesh. It can reach lower vertex counts

## Every frame

1. **Skinning:** find the target positions of the cloth
2. **Integration:** move the cloth with inertia, gravity and damping
3. **Constraints:** enforce stretch, bending, shape and the maximum swing distance
4. **Collision:** push the cloth out of the Physics Asset and other cloth
5. **Output:** apply the result to the render vertices and update normals

Steps 2 to 4 target 60 Hz and repeat according to the substep and iteration counts. Steps 3 and 4 alternate.

## Profiling GPU collisions

When cloth contacts and skinned surfaces are both active, the GPU builds separate spatial hashes. Cloth triangles update every substep. Unsimulated parts of the same mesh and a separate Body Mesh stay fixed within a physics tick, so their hash is built once per tick.

During playback in the editor, run `chiffon.ProfileCollision 1` in the console and search the Output Log for `Collision GPU profile`. Increase the number for each new sample. Times are totals in milliseconds for the sampled frame.

- `hashMs` measures the cloth or combined hash build. `skinHashMs` measures the separate skin hash build.
- `clothBuildMs` covers cloth candidate search and contact generation. `clothSolveMs` measures the contact solve and `applyMs` covers applying corrections.
- `skinFirstMs` and `skinRepeatMs` cover triangle search and push-out on the first and subsequent iterations of each substep.

The sampled frame uses synchronous compute and a separate triangle contact pass. For normal GPU cost comparisons, exclude that frame and use the same animation interval.

`chiffon.CandidateCache 1` (default) reuses candidates for simple contacts. Mode `2` also reuses skinned candidates alongside cloth contacts. Caching requires at least two iterations. Movement beyond the margin, a cell change or capacity overflow triggers a full search. Storing candidates can cost more than it saves on some meshes. Mode `0` disables caching.

## Lightweight Mode

Enabled by default. Lightweight Mode skips cloth continuous collision detection (CCD) and edge-to-edge contacts. Both modes use each card’s **Bend Stiffness**. Set it to 0 to disable bending on that card. Configured body surfaces, spheres, capsules and other swings still participate in contact. Enable **Self Collision in Lightweight Mode** on a swing to include self contact. One-way and two-way soft body contacts are available.

Set **Solver Mode** to **CPU Async** on the deformer to run Lightweight Mode on the CPU. When all active cloth cards have zero bend stiffness and there are at least 1,024 particles, workers share particle updates and distance constraints with disjoint endpoints. Smaller cloths and cloths with active bend constraints run on one worker. To compare both paths, play the same animation and watch **CPU solver** in the performance view while switching between `chiffon.CpuParallel 0` (serial) and `chiffon.CpuParallel 1` (allow parallel work, default).

## When it runs

With the default GPU Auto mode, cloth is simulated after the bones are finalized and before the cloth is drawn. When possible, it uses Async Compute to run alongside other rendering work.

When it cannot run early, it runs at the end of the frame (GPU Normal). This also applies when morph targets are included in the simulation.
