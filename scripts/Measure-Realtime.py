"""Summarize a complete Test-Realtime.ps1 output directory. Percentiles use nearest ranks."""
import argparse
from collections import defaultdict
import csv
import json
import math
from pathlib import Path
import re
import statistics


def rows(path):
    with path.open(encoding='utf-8-sig', newline='') as f:
        yield from csv.DictReader(f)


def distribution(values):
    data = sorted(values)
    if not data:
        return None
    return dict(n=len(data), p50=data[(len(data)-1)//2], p95=data[math.ceil(.95*len(data))-1],
                p99=data[math.ceil(.99*len(data))-1], maximum=data[-1])


def ends(values):
    # Compare equal windows. Exclude the first few seconds of process startup.
    if len(values) < 2:
        return None
    n = min(300, max(1, len(values)//5))
    return dict(samples_each=n, first=statistics.median(values[:n]), last=statistics.median(values[-n:]))


def summarize(folder):
    lines = (folder / 'run.txt').read_text(encoding='utf-8-sig').splitlines()
    params = dict(pair.split('=', 1) for pair in ' '.join(lines).split())
    restarts, frames = int(params['restarts']), int(params['seconds']) * 60
    log = (folder / 'Player.log').read_text(encoding='utf-8-sig', errors='replace')
    if not re.search(r'^LIVE_(?:COMPLETE|PASS) Direct3D' + params['api'] + r'$', log, re.M):
        raise ValueError('No normal Player exit marker')
    counts = ('accepted', 'decoded', 'rendered', 'dropped', 'packet_drops')
    totals, steady = dict.fromkeys(counts, 0), dict.fromkeys(counts, 0)
    samples, first, last = defaultdict(list), {}, {}
    max_gap, late = 0, []
    zero = int(params['api'] == '12')
    for r in rows(folder / 'frames.csv'):
        key = int(r['round']), int(r['channel'])
        if int(r['zero_copy']) != zero or not 0 <= int(r['queued']) <= 3:
            raise ValueError(f'Unexpected output state at {key}')
        max_gap = max(max_gap, float(r['max_gap_ms']))
        if key[1] == 0 and r.get('feed_late_ms'):
            late.append(float(r['feed_late_ms']))
        if r['event'] == 'sample':
            samples[key].append(r)
        elif r['event'] == 'start':
            first[key] = r
        elif r['event'] in ('cut', 'drain'):
            last[key] = r
    channels = []
    for round_id in range(restarts + 1):
        for channel in range(4):
            key = round_id, channel
            end = last[key]
            if end['event'] != ('drain' if round_id == restarts else 'cut') or int(end['pushed']) != frames:
                raise ValueError(f'Incomplete round {key}')
            if end['event'] == 'drain' and (int(end['rendered']) + int(end['dropped']) != int(end['decoded'])
                    or int(end['accepted']) != frames or int(end['queued']) != 0):
                raise ValueError(f'Incomplete drain {key}')
            for field in counts:
                totals[field] += int(end[field])
                if samples[key]:
                    steady[field] += int(end[field]) - int(samples[key][0][field])
            if not restarts:
                channels.append({field: int(end[field]) for field in counts})
    timeline = sorted((r for group in samples.values() for r in group), key=lambda r: (int(r['round']), float(r['ms'])))
    ages = [float(r['age_ms']) for r in timeline]
    memory = [r for r in rows(folder / 'memory.csv') if float(r['seconds']) >= 10]
    gpu = [float(r['adapter_dedicated_bytes']) / 2**20 for r in memory if r.get('adapter_dedicated_bytes')]
    result = dict(name=folder.name, config=params, totals_at_cut_or_drain=totals, after_first_sample=steady,
                  final_rounds=len(last)//4, channels=channels,
                  first_pixels_ms=distribution([float(v) for v in re.findall(r'first_pixels_ms=([0-9.]+)', log)]),
                  close_ms=distribution([float(v) for v in re.findall(r'close_ms=([0-9.]+)', log)][1:]),
                  recovery_ms=distribution([float(v) for v in re.findall(r'recovery_ms=([0-9.]+)', log)]),
                  initial_age_ms=distribution([float(r['age_ms']) for r in first.values()]),
                  age_ms=distribution(ages), age_window_ms=ends(ages),
                  source_age_ms=distribution([float(r['source_age_ms']) for r in timeline if r.get('source_age_ms')]),
                  max_observed_submit_gap_ms=max_gap, feed_late_ms=distribution(late),
                  private_mib=ends([float(r['private_bytes']) / 2**20 for r in memory]),
                  working_set_mib=ends([float(r['working_set']) / 2**20 for r in memory]),
                  handles=ends([int(r['handles']) for r in memory]), adapter_total_mib=ends(gpu))
    if not restarts:
        result['submitted_per_channel_per_source_second'] = round(60 * totals['rendered'] / (4 * frames), 5)
        result['every_input_submitted'] = totals['rendered'] == frames * 4 and not (totals['dropped'] or totals['packet_drops'])
        result['steady_drop_pct'] = round(100 * steady['dropped'] / max(1, steady['dropped'] + steady['rendered']), 5)
    return result


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('runs', nargs='+', type=Path)
    print(json.dumps([summarize(folder) for folder in cli.parse_args().runs], indent=2))
