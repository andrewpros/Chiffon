"""Deterministic cases and streaming reports for the editor inspection session."""
import csv
import json
import math
from pathlib import Path


FIELDS = ('count pins shapes contacts penetrating pinned_inside multiple worst_vertex worst_bone '
          'near_body behind cuts cut_face turned unbound new_cuts new_penetrating new_cut_face body_samples '
          'depth shortfall body_depth travel offset step stretch seam follow added_depth gpu_ms').split()
PEAKS = 'depth added_depth offset travel step stretch seam follow cuts new_cuts contacts penetrating pinned_inside multiple new_penetrating shortfall near_body behind body_depth turned'.split()
MASKS = {1: 'physics', 2: 'skin', 4: 'self', 8: 'between', 16: 'backstop'}
ZERO = (0, 0, 0)


def scenarios(mask, detailed):
    """Each case starts fresh. Wind includes the same still lead-in as the gravity control."""
    n = 120 if detailed else 40
    calm = [ZERO] * n
    yield 'B', 0, False, calm
    seen = {0, mask}
    for bit, name in MASKS.items():
        for variant, value in [('only_', mask & bit), ('without_', mask & ~bit)]:
            if value not in seen:
                yield variant + name, value, False, calm
                seen.add(value)
    yield 'C', mask, False, calm
    yield 'gravity', mask, True, calm
    labels = ('X', 'XY', 'Y', '-XY', '-X', '-X-Y', '-Y', 'X-Y')
    horizontal = [(label, (math.cos(i * math.pi / 4), math.sin(i * math.pi / 4), 0))
                  for i, label in enumerate(labels)]
    all_directions = horizontal + [('up', (0, 0, 1)), ('down', (0, 0, -1))]
    sweeps = [(5, horizontal), (10, all_directions)] if detailed else [(5, all_directions)]
    for speed, directions in sweeps:
        for label, direction in directions:
            wind = tuple(round(x * speed, 6) for x in direction)
            yield f'{speed}_{label}', mask, True, calm + [wind] * n + calm
    yield 'gust', mask, True, calm + [(10, 0, 0)] * (n // 4) + calm
    yield 'reverse', mask, True, calm + [(5, 0, 0)] * (n // 2) + [(-5, 0, 0)] * (n // 2) + calm


class Report:
    def __init__(self, folder, config):
        self.folder, self.config = folder, config
        self.cases, self.maps, self.times = {}, {}, []
        self.n = 120 if config['detailed'] else 40
        self.groups = len(config['cards'])
        self.stream = (folder / 'frames.csv').open('w', newline='', encoding='utf-8')
        self.csv = csv.writer(self.stream)
        self.csv.writerow(['case', 'frame', 'vx', 'vy', 'vz', 'group'] + FIELDS)

    def record(self, session, name, start, winds, rows):
        data = rows.splitlines()
        if len(data) != len(winds) * self.groups:
            raise ValueError('Unexpected number of rows from inspection session')
        case = self.cases.setdefault(name, [dict(peak={}, frames={}, over_limit=0, cut_frames=0)
                                            for _ in range(self.groups)])
        shots = {}
        for index, line in enumerate(data):
            local, g = divmod(index, self.groups)
            frame = start + local
            fields = line.split(',')
            if len(fields) != len(FIELDS):
                raise ValueError('Incompatible inspection format')
            self.csv.writerow([name, frame, *winds[local], g, *fields])
            wind = name not in ('A', 'B', 'C', 'gravity') and not name.startswith(('only_', 'without_'))
            if wind and frame < self.n:
                continue
            r = dict(zip(FIELDS, [int(v) for v in fields[:19]] + [float(v) for v in fields[19:]]))
            if g == 0 and wind and r['gpu_ms'] >= 0:
                self.times.append(r['gpu_ms'])
            stats = case[g]
            if not r['count']:
                continue
            stats['last'] = r
            stats['over_limit'] += int(r['depth'] > self.config['tolerance_mm'])
            stats['cut_frames'] += int(r['new_cuts'] > 0)
            for key in PEAKS:
                if r[key] > stats['peak'].get(key, -1):
                    stats['peak'][key] = r[key]
                    stats['frames'][key] = frame
                    if key == 'depth':
                        stats['vertex'] = r['worst_vertex']
                        stats['bone'] = self.config['bones'][r['worst_bone']] if r['worst_bone'] >= 0 else None
                    elif key == 'new_cuts':
                        stats['face'] = r['new_cut_face']
            if name in ('A', 'C', 'gravity') and (name == 'A' or frame == self.n - 1):
                shots[g, name] = (0, name, -1 if name == 'A' else local, frame)
            if wind:
                for key in ('depth', 'new_cuts', 'offset'):
                    score = r[key]
                    if score > max(shots.get((g, key), (0,))[0], self.maps.get((g, key), {}).get('value', 0)):
                        shots[g, key] = score, name, local, frame
        for (g, key), (value, case_name, local, frame) in shots.items():
            self.maps[g, key] = dict(group=g, kind=key, value=value, case=case_name, frame=frame,
                                     points=session.capture_points(local, g))

    def finish(self):
        self.stream.close()
        result = []
        tol = self.config['tolerance_mm']
        for g, card in enumerate(self.config['cards']):
            a = self.cases['A'][g].get('last')
            if not a:
                result.append(dict(group=g, name=card, flags=['no_vertices']))
                continue
            c = self.cases['C'][g]['last']
            still = self.cases['gravity'][g]['last']
            wind = {k: v[g] for k, v in self.cases.items() if k[0].isdigit() or k in ('gust', 'reverse')}
            worst = {}
            for key in PEAKS:
                case = max(wind, key=lambda k: wind[k]['peak'][key])
                entry = wind[case]
                worst[key] = dict(case=case, frame=entry['frames'][key], value=entry['peak'][key])
                if key == 'depth':
                    worst[key].update(vertex=entry['vertex'], bone=entry['bone'])
                if key == 'new_cuts':
                    worst[key]['face'] = entry['face']
            remaining = max(s['last']['offset'] for s in wind.values())
            flags = []
            for condition, label in [
                (a['penetrating'], 'initial_inside'), (a['pinned_inside'], 'initial_pinned'),
                (a['cuts'], 'initial_cuts'), (c['offset'] > tol, 'initial_push'),
                (c['new_cuts'], 'initial_new_cuts'), (still['new_cuts'], 'gravity_new_cuts'),
                (worst['new_cuts']['value'], 'new_cuts'), (worst['depth']['value'] > tol, 'inside'),
                (worst['offset']['value'] < tol, 'low_motion'), (remaining > tol, 'residual'),
                (worst['stretch']['value'] > 1.5, 'stretch_over_1.5'),
                (worst['follow']['value'] > tol, 'follow_drift'),
                (worst['turned']['value'], 'turned'),
                (still['step'] > tol, 'unsettled_control'), (not a['body_samples'], 'no_body_test'),
                (not a['shapes'], 'no_shapes'), (not worst['contacts']['value'] and a['shapes'], 'no_contact'),
                (a['unbound'], 'unbound'), (worst['seam']['value'] > tol, 'seam')]:
                if condition:
                    flags.append(label)
            result.append(dict(group=g, name=card, flags=flags, initial_push_mm=c['offset'],
                               remaining_mm=remaining, worst=worst))
        self.times.sort()
        gpu = dict(samples=len(self.times))
        if self.times:
            gpu.update(median_ms=self.times[len(self.times)//2], p95_ms=self.times[int(len(self.times)*.95)])
        report = dict(config=self.config, gpu=gpu, cards=result, cases=self.cases)
        dest = self.folder / 'report.json'
        dest.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
        html = self.folder / 'inspection.html'
        payload = json.dumps(dict(cards=result, maps=list(self.maps.values())), ensure_ascii=False)
        template = Path(__file__).with_name('inspection.html').read_text(encoding='utf-8')
        html.write_text(template.replace('/*DATA*/', payload.replace('<', r'\u003c')), encoding='utf-8')
        return dict(report=str(dest), heatmap=str(html), csv=str(self.folder / 'frames.csv'),
                    initial_inside=str(sum(x.get('last', {}).get('penetrating', 0) for x in self.cases['A'])),
                    initial_pinned=str(sum(x.get('last', {}).get('pinned_inside', 0) for x in self.cases['A'])),
                    initial_cuts=str(sum(x.get('last', {}).get('cuts', 0) for x in self.cases['A'])),
                    gpu=json.dumps(gpu), flags=json.dumps({x['group']: x['flags'] for x in result}))
