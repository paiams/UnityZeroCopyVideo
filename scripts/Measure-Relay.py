"""Summarize a completed Test-Relay run. All rates exclude unobserved session boundaries."""
import csv
from collections import defaultdict
from pathlib import Path
import json
import math
import statistics as st
import sys


def rows(name):
    with (folder / name).open(encoding='utf-8-sig') as f:
        for row in csv.DictReader(f):
            yield {k: int(v) for k, v in row.items()}


def stats(values):
    v = sorted(values)
    return dict(n=len(v), median=round(st.median(v), 3), p95=round(v[math.ceil(.95*len(v))-1],3),
                minimum=round(v[0],3), maximum=round(v[-1],3))


def summarize():
    log = (folder / 'Player.log').read_text(encoding='utf8', errors='replace').splitlines()
    if 'RELAY_COMPLETE' not in log:
        raise ValueError('No normal Player completion')
    outages = list(rows('outages.csv'))
    groups = defaultdict(list)
    for r in rows('relay.csv'):
        assert r['zero_copy'] == 1 and 0 <= r['queued'] <= 3 and 0 <= r['marker'] < 600
        groups[r['channel'], r['session']].append(r)
    expected = {(i, k+1) for i in range(4) for k in range(1+sum(o['channel']==i for o in outages))}
    if groups.keys() != expected:
        raise ValueError('Missing sessions or an unexpected reset')
    drift, rates, gaps = [], [], []
    steady = dict.fromkeys(['packets','skipped','decoded','submitted','dropped'], 0)
    span = 0
    for key, g in groups.items():
        if len(g) < 2:
            raise ValueError(f'Insufficient samples {key}')
        duration = g[-1]['ms'] - g[0]['ms']
        span += duration
        frames = 0
        for a,b in zip(g,g[1:]):
            n = (b['marker']-a['marker']) % 600
            assert 0 < n <= 180 and 0 < b['ms'] - a['ms'] <= 2500 and b['submitted'] > a['submitted']
            frames += n
            gaps.append(b['max_gap_ms'])
        # Relative phase drift only. There is no synchronized sender timestamp in this test.
        drift.append(duration - frames*1000/60)
        rates.append(frames*1000/duration)
        for k in steady:
            steady[k] += g[-1][k]-g[0][k]
    return dict(outages=len(outages), sessions=len(groups), channel_seconds=span/1000,
                cleared_ms=stats(x['cleared_ms'] for x in outages) if outages else None,
                resumed_ms=stats(x['resumed_ms'] for x in outages) if outages else None,
                marker_advance_fps_by_session=stats(rates), phase_drift_ms_by_session=stats(drift),
                submission_gap_maxima_ms=stats(gaps), steady=steady,
                submitted_fps=round(steady['submitted']*1000/span,4),
                skipped_to_first_sample=sum(g[0]['skipped'] for g in groups.values()),
                dropped_to_first_sample=sum(g[0]['dropped'] for g in groups.values()))


if __name__ == '__main__':
    folder = Path(sys.argv[1])
    print(json.dumps(summarize(), indent=2))
