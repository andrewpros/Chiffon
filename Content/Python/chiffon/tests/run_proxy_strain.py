"""D3D12 -ExecutePythonScript test for the reduced Galnera LOD 0 fixture. No edits or recook."""
import base64
import math
import statistics
import struct
import traceback

import unreal
from chiffon.inspection_report import FIELDS


# CapturePoints packs each group's vertices in ascending render ID order.
# Group, local endpoints, rest length (mm). These edges grew to 137, 66 and 41 mm.
EDGES = ((1, 695, 697, 13.71),      # Ponytail, 50574–50576
         (2, 2726, 2728, 3.16),     # Long Sidelocks, 40113–40115
         (3, 427, 428, 9.50))       # Fringe and Short Locks, 35357–35358
# Two runs in the middle of the ponytail turned through 134 and 120 degrees.
RUNS = ((3573, 3574, 3575), (3567, 3568, 3569))


def turn_degrees(points, run):
    a, b, c = (struct.unpack_from('<fff', points, 16 * i) for i in run)
    cosine = sum((y - x) * (z - y) for x, y, z in zip(a, b, c)) / (math.dist(a, b) * math.dist(b, c))
    assert math.isfinite(cosine)
    return math.degrees(math.acos(max(-1, min(1, cosine))))


def edge_mm(points, first, second):
    a, b = (struct.unpack_from('<fff', points, 16 * i) for i in (first, second))
    result = 10 * math.dist(a, b)
    assert math.isfinite(result)
    return result


def coincident_pairs(points):
    # Include split render vertices as well as disconnected pieces of the same card.
    by_position = {}
    for i, point in enumerate(struct.iter_unpack('<fff4x', points)):
        others = by_position.setdefault(point, [])
        for j in others:
            yield j, i
        others.append(i)


def inspect():
    asset = unreal.load_asset('/Game/NewFolder/NewFolder3/CH_SK_Galnera_PhysicsAsset')
    state = unreal.ChiffonAutomationLibrary.get_state(asset)
    lod = state.get_editor_property('LODs')[0]
    assert lod.current, lod.cache_issue
    assert list(lod.swing_particles)[1:4] == [690, 374, 573], 'Expected reduced Galnera hair'
    count = len(state.swings)
    session = unreal.ChiffonInspectionSession()
    assert session.prepare_inspection(asset, 0, []), session.failure
    reference = [base64.b64decode(session.capture_points(-1, edge[0])) for edge in EDGES]
    rest = [edge_mm(points, edge[1], edge[2]) for points, edge in zip(reference, EDGES)]
    pairs = [list(coincident_pairs(points)) for points in reference]
    # These disconnected vertices used to separate by 33.48 mm and 11.59 mm.
    assert (107, 5975) in pairs[0] and (3068, 3400) in pairs[2]
    assert all(turn_degrees(reference[0], run) < 12 for run in RUNS)
    assert all(abs(length - edge[3]) < 0.01 for length, edge in zip(rest, EDGES)), rest

    for speed in (10, -10):
        calm = [unreal.Vector(0, 0, 0)] * 120
        wind = [unreal.Vector(0, speed, 0)] * 120
        assert session.submit_frames(calm + wind + calm, session.enabled_mask, True, True, False), session.failure
        frame = 0
        peak_edge, peak_seam = rest.copy(), 0
        peak_gap = [0] * 3
        peak_turn = [0] * len(RUNS)
        stretch, travel, gpu = [1] * 3, [0] * 3, []
        while frame < 360:
            yield
            rows = session.collect_frames().splitlines()
            assert not session.failure, session.failure
            assert len(rows) % count == 0
            for local in range(len(rows) // count):
                if frame >= 120:
                    for i, edge in enumerate(EDGES):
                        points = base64.b64decode(session.capture_points(local, edge[0]))
                        if i == 0:
                            for j, run in enumerate(RUNS):
                                peak_turn[j] = max(peak_turn[j], turn_degrees(points, run))
                        peak_edge[i] = max(peak_edge[i], edge_mm(points, edge[1], edge[2]))
                        for a, b in pairs[i]:
                            peak_gap[i] = max(peak_gap[i], edge_mm(points, a, b))
                        row = rows[local * count + i + 1].split(',')
                        assert len(row) == len(FIELDS)
                        stats = dict(zip(FIELDS, map(float, row)))
                        stretch[i] = max(stretch[i], stats['stretch'])
                        travel[i] = max(travel[i], stats['travel'])
                        peak_seam = max(peak_seam, stats['seam'])
                        if i == 0 and stats['gpu_ms'] >= 0:
                            gpu.append(stats['gpu_ms'])
                frame += 1
        unreal.log(f'Proxy strain {speed} m/s: edge_mm={peak_edge}, gap_mm={peak_gap}, stretch={stretch}, '
                   f'turn_deg={peak_turn}, travel_mm={travel}, seam_mm={peak_seam}, '
                   f'gpu_ms={statistics.median(gpu) if gpu else None}')
        assert max(peak_turn) < 60, peak_turn
        assert all(length < 1.5 * initial for length, initial in zip(peak_edge, rest)), peak_edge
        assert peak_gap[0] < 3.5 and peak_gap[1] < 0.01 and peak_gap[2] < 1, peak_gap
        assert peak_seam < 0.01, peak_seam
        assert all(t > minimum for t, minimum in zip(travel, (150, 40, 50))), travel
        assert stretch[0] < 1.6 and max(stretch[1:]) < 4.5, stretch
    unreal.log('CHIFFON_PROXY_STRAIN_PASSED')


def tick(dt):
    try:
        next(work)
        return
    except StopIteration:
        pass
    except Exception:
        unreal.log_error(traceback.format_exc())
    unreal.unregister_slate_post_tick_callback(handle)
    unreal.EditorPythonScripting.set_keep_python_script_alive(False)


work = inspect()
unreal.EditorPythonScripting.set_keep_python_script_alive(True)
handle = unreal.register_slate_post_tick_callback(tick)
