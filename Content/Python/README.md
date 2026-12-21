# Chiffon editor automation

UE 5.8 loads this package from `init_unreal.py`. PythonScriptPlugin and ToolsetRegistry register `chiffon.tools.ChiffonTools` and three Agent Skills. ModelContextProtocol exposes them to MCP clients.

Use `ListSkills` and `GetSkills` on `ToolsetRegistry.AgentSkillToolset` to discover and load the guides. Use `describe_toolset` for tool parameters, return fields, units and editor prerequisites.

| Skill | Workflow |
| --- | --- |
| ChiffonTuning | Create or adjust swings, inspect before and after a fix, then visually check the saved result in motion. |
| ChiffonInspection | Check the reference pose and wind response without animation, asset edits or changes to the preview. |
| ChiffonOptimization | Measure preview cost and compare quality in separate runs before and after each change. |

## Tuning

Start with `get_state` and `get_diagnostics`. Use standard object tools for reflected settings and standard asset tools for discovery, opening and saving. A swing belongs to its deformer. Use the returned object reference when names repeat. Use the swing ordering tools to keep collision and Follow references consistent.

Use `detect_bone_chain_candidates` on the deformer to inspect accessory ranges. Submit selected rows to `generate_swings_from_bone_chains`. Only edit the suggested name. The generator appends root-pinned cloth swings and rebuilds the simulated LODs.

After edits, use `rebuild` for stale LODs. Recooking resets the simulation. Save the owning deformer explicitly when requested.

## Inspection

Use a rendering editor with the GPU solver and a current cook for the chosen LOD. For an inspection-only request, report a stale cook and leave it unchanged. Pass the following arguments to `start_inspection`, replacing the example object path and skin material slots.

```json
{
  "deformer": {"refPath": "/Game/Characters/CH_Outfit.CH_Outfit"},
  "body_slots": ["Body", "Face"],
  "lod": 0,
  "detailed": false,
  "unit_wind": true,
  "tolerance_mm": 1.0
}
```

- Use `body_slots: []` for a configured separate body. Without either source, the body surface check is skipped.
- Standard tests 10 directions at 5 m/s. Detailed tests 8 horizontal directions at 5 m/s and all 10 directions at 10 m/s. Both add gust and reversal cases.
- Unit wind sets both wind factors to 1 during inspection only. Set `unit_wind` to `false` to compare authored wind response.

Run one inspection at a time. Pass the returned `run_id` to `get_inspection` until the state leaves `running`, or to `cancel_inspection` to stop. Only a `completed` run has full results. The `frames` count includes reused still-air frames, also reported in `reused`. Open the returned JSON report, CSV and HTML heatmap under the plugin's `Saved/Inspections/<run_id>`.

## Optimization

Enable cloth and timing in the preview. Collect several available `get_performance` windows with distinct timestamps under matching conditions. Run inspection separately with the same LOD, body, wind and tolerance settings before and after the change. Use preview timings for runtime cost and inspection reports for quality. Check motion visually in the same playback interval and camera view.

## Verification

- Run `chiffon/tests/run_mcp_smoke.py` in an editor with `-ModelContextProtocolStartServer -ModelContextProtocolPort=8019` and `-ExecutePythonScript=<absolute script path>`. It verifies registry and HTTP dispatch, all three skills and transient authoring. Check for `CHIFFON_AUTHORING_TESTS_PASSED` and `CHIFFON_MCP_HTTP_TEST_PASSED` in the log. Add `-ChiffonTestPreview -d3d12` to exercise live preview timing.
- Add `-ChiffonChainMesh=/Game/Path/To/Mesh` to the smoke test with a mesh that has multiple accessory branches. It checks grouping, pins, rollback, Undo/Redo and creation over HTTP using transient deformers. Look for `CHAIN_TEST_PASSED` and `CHIFFON_BONE_CHAIN_HTTP_PASSED`.
- Run `chiffon/tests/run_inspection.py` separately with `-ExecutePythonScript=<absolute script path> -d3d12 -ChiffonInspect=/Game/Characters/CH_Outfit -ChiffonBodySlots=Body,Face`. Supply a cooked deformer with movable vertices and matching body slots. Add `-ChiffonInspectDetailed` for the full sweep. Look for `CHIFFON_INSPECTION_PASSED`.
- Run native automation `Chiffon.Editor.Automation` and `Chiffon.Follow.Cook` for priority, masks, bindings and undo.
- `chiffon.tests.test_tools.ChiffonToolTests` also exercises opening, saving and resetting previews. Supply a disposable test-copy deformer and compatible animation. This suite saves the copy.
