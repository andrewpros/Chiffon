"""Run in a D3D12 editor with -ExecutePythonScript. Only a transient deformer is modified."""
import traceback
import unreal


asset = unreal.ChiffonDeformer()
asset.set_editor_property('mesh', unreal.load_asset('/Game/Characters/Mannequins/Meshes/SKM_Manny_Simple'))
asset.set_editor_property('wind_multiplier', 0.0)
card = unreal.ChiffonAutomationLibrary.add_swing(asset, 'Zero wind')
card.set_editor_property('selection', unreal.ChiffonSelection.MANUAL_VERTICES)
card.set_editor_property('selected_vertices', list(range(240)))
card.set_editor_property('enable_reduction', False)
card.set_editor_property('wind_response', 0.0)
unreal.ChiffonAutomationLibrary.rebuild(asset)
session = unreal.ChiffonInspectionSession()
assert session.prepare_inspection(asset, 0, []), session.failure
wind = [unreal.Vector(5, 0, 0)] * 8
assert session.submit_frames(wind, 0, False, True, False)
travel = []


def tick(dt):
    try:
        rows = session.collect_frames()
        assert not session.failure, session.failure
        if not rows:
            return
        from chiffon.inspection_report import FIELDS
        travel.append(float(rows.splitlines()[-1].split(',')[FIELDS.index('travel')]))
        if len(travel) < 2:
            assert session.submit_frames(wind, 0, False, True, True)
            return
        assert asset.get_editor_property('wind_multiplier') == 0
        assert card.get_editor_property('wind_response') == 0
        assert travel[1] > travel[0] + 1.0, travel
        unreal.log('CHIFFON_INSPECTION_WIND_PASSED ' + str(travel))
    except Exception:
        unreal.log_error(traceback.format_exc())
    unreal.unregister_slate_post_tick_callback(callback)
    unreal.EditorPythonScripting.set_keep_python_script_alive(False)


unreal.EditorPythonScripting.set_keep_python_script_alive(True)
callback = unreal.register_slate_post_tick_callback(tick)
