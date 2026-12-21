"""One nonblocking GPU inspection at a time. The source asset is only read during preparation."""
import math
from pathlib import Path
import traceback
import uuid

import unreal

from .inspection_report import MASKS, Report, ZERO, scenarios


_results = {}
_active = None


def start(deformer, slots, lod, detailed, unit_wind, tolerance_mm):
    global _active
    if _active:
        raise RuntimeError(f'Inspection already running: {_active}')
    if not math.isfinite(tolerance_mm) or tolerance_mm <= 0:
        raise ValueError('tolerance_mm must be positive and finite')
    session = unreal.ChiffonInspectionSession()
    if not session.prepare_inspection(deformer, lod, slots):
        raise ValueError(session.failure)
    plan = list(scenarios(session.enabled_mask, detailed))
    cards = list(deformer.get_editor_property('settings'))
    config = dict(asset=deformer.get_path_name(), lod=lod, body_slots=list(slots), body_faces=session.body_faces,
                  wind_multiplier=deformer.get_editor_property('wind_multiplier'),
                  wind_responses=[c.get_editor_property('wind_response') for c in cards],
                  modes=[str(c.get_editor_property('mode')) for c in cards],
                  bones=list(map(str, session.shape_bones)), cards=[str(c.get_editor_property('swing_name')) for c in cards],
                  unit_wind=unit_wind, detailed=detailed, tolerance_mm=tolerance_mm, hz=60,
                  mask_legend=MASKS, enabled_mask=session.enabled_mask,
                  plan={k: dict(mask=m, gravity=b, frames=len(w)) for k, m, b, w in plan})
    run_id = uuid.uuid4().hex
    folder = Path(__file__).resolve().parents[3] / 'Saved' / 'Inspections' / run_id
    folder.mkdir(parents=True)
    report = Report(folder, config)
    state = dict(run_id=run_id, state='running', case='A', frames='0',
                 total=str(sum(len(w) for _, _, _, w in plan)), folder=str(folder))
    try:
        report.record(session, 'A', 0, [ZERO], session.reference_rows)
        job = _Job(session, plan, state, report)
        job.callback = unreal.register_slate_post_tick_callback(job.tick)
    except Exception:
        report.stream.close()
        raise
    _active = run_id
    _results[run_id] = state
    if len(_results) > 32:
        _results.pop(next(iter(_results)))
    return dict(state)


def status(run_id, cancel=False):
    if run_id not in _results:
        raise ValueError('Unknown or expired inspection ID')
    state = _results[run_id]
    if cancel and state['state'] == 'running':
        state['state'] = 'cancelling'
    return dict(state)


class _Job:
    def __init__(self, session, plan, state, report):
        self.session, self.plan, self.state, self.report = session, plan, state, report
        self.case = self.frame = 0
        self.pending = False
        self.calm_rows = ''
        self.callback = None
        self.state['reused'] = '0'

    def submit_case(self):
        s = self.session
        name, mask, gravity, winds = self.plan[self.case]
        self.state['case'] = name
        save = name == 'gravity'
        restore = gravity and not save
        self.frame = 0
        if restore:
            # Keep the original timeline and CSV, including all pre-wind frames.
            n = self.report.n
            if not self.calm_rows or winds[:n] != [ZERO] * n:
                raise RuntimeError('Wind case does not match the saved still-air history')
            self.report.record(s, name, 0, winds[:n], self.calm_rows)
            self.frame = n
            self.state['frames'] = str(int(self.state['frames']) + n)
            self.state['reused'] = str(int(self.state['reused']) + n)
        if not s.submit_frames([unreal.Vector(*v) for v in winds[self.frame:]], mask, gravity, not restore,
                               self.report.config['unit_wind'], save, restore):
            raise RuntimeError(s.failure)
        self.pending = True

    def tick(self, dt):
        global _active
        try:
            s = self.session
            if self.state['state'] == 'cancelling':
                if not s.drain_inspection():
                    return
                self.state['state'] = 'cancelled'
            else:
                if self.pending:
                    rows = s.collect_frames()
                    if s.failure:
                        raise RuntimeError(s.failure)
                    if not rows:
                        return
                    name, _, _, winds = self.plan[self.case]
                    batch = winds[self.frame:self.frame + 8]
                    self.report.record(s, name, self.frame, batch, rows)
                    self.frame += len(batch)
                    self.state['frames'] = str(int(self.state['frames']) + len(batch))
                    if self.frame < len(winds):
                        return
                    if name == 'B':
                        s.mark_baseline()
                    if name == 'gravity':
                        self.calm_rows = s.calm_rows
                    self.pending = False
                    self.case += 1
                if self.case < len(self.plan):
                    self.submit_case()
                    return
                self.state.update(self.report.finish(), state='completed')
        except Exception as exc:
            self.state.update(state='failed', error=str(exc))
            unreal.log_error(traceback.format_exc())
        self.report.stream.close()
        _active = None
        unreal.unregister_slate_post_tick_callback(self.callback)
