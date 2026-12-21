"""Run with -ExecutePythonScript, D3D12 and -ChiffonInspect=<asset> -ChiffonBodySlots=Slot1,Slot2.

Supply -ChiffonInspectDetailed for the full sweep. No animation, editing or saving.
"""
import json
from pathlib import Path
from time import perf_counter
import traceback

import unreal
import chiffon


def call(name, **args):
    result = unreal.ToolsetRegistry.execute_tool('chiffon.tools.ChiffonTools', name, json.dumps(args))
    assert not result.get_editor_property('error'), result.get_editor_property('error')
    return json.loads(result.get_editor_property('value'))['returnValue']


def snapshot():
    return (asset.get_editor_property('wind_multiplier'),
            [c.get_editor_property('wind_response') for c in asset.get_editor_property('settings')])


def tick(dt):
    global previous
    try:
        progress = call('get_inspection', run_id=run_id)
        if progress['case'] != previous:
            previous = progress['case']
            unreal.log(f"Chiffon inspection {previous}  {progress['frames']}/{progress['total']}")
        if progress['state'] == 'running':
            return
        assert progress['state'] == 'completed', progress
        elapsed = perf_counter() - started
        assert progress['total'] == progress['frames']
        assert snapshot() == original
        assert Path(progress['heatmap']).is_file() and Path(progress['csv']).is_file()
        report = json.loads(Path(progress['report']).read_text(encoding='utf-8'))
        assert report['config']['unit_wind']
        assert not slots or report['config']['body_faces']
        assert {'A', 'B', 'C', 'gravity', 'gust', 'reverse'} <= set(report['cases'])
        plan = report['config']['plan']
        cases = [name for name, options in plan.items() if options['gravity'] and name != 'gravity']
        horizontal = ('X', 'XY', 'Y', '-XY', '-X', '-X-Y', '-Y', 'X-Y')
        directions = horizontal + ('up', 'down')
        expected = [f'5_{d}' for d in (horizontal if detailed else directions)]
        if detailed:
            expected.extend(f'10_{d}' for d in directions)
        assert cases == expected + ['gust', 'reverse'], cases
        assert int(progress['reused']) == len(cases) * plan['gravity']['frames']
        assert int(progress['total']) == sum(options['frames'] for options in plan.values())
        assert len(report['cards']) == len(original[1])
        assert any(c.get('worst', {}).get('offset', {}).get('value', 0) > 0 for c in report['cards'])
        unreal.log(f"CHIFFON_INSPECTION_PASSED {elapsed:.2f}s {progress['folder']}")
    except Exception:
        unreal.log_error(traceback.format_exc())
    unreal.unregister_slate_post_tick_callback(callback)
    unreal.EditorPythonScripting.set_keep_python_script_alive(False)


assert chiffon.register()
command = unreal.SystemLibrary.get_command_line()
_, _, params = unreal.SystemLibrary.parse_command_line(command)
asset = unreal.load_asset(params['ChiffonInspect'])
slots = [s.strip() for s in params.get('ChiffonBodySlots', '').split(',') if s.strip()]
original = snapshot()
previous = ''
detailed = '-ChiffonInspectDetailed' in command
started = perf_counter()
run_id = call('start_inspection', deformer={'refPath': asset.get_path_name()}, body_slots=slots,
              detailed=detailed, unit_wind=True)['run_id']
unreal.EditorPythonScripting.set_keep_python_script_alive(True)
callback = unreal.register_slate_post_tick_callback(tick)
