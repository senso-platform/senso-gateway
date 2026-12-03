#!/usr/bin/env python3
"""Synthetic scenarios for three devices; all timestamps are virtual milliseconds."""
import argparse
from pathlib import Path
from scenarios import save

# device, metric, normal baseline/step, spike, warning, critical, stuck
PROFILES = (
    ('sensor-001', 'temperature', 20, 0.5, 35, 85, 120, 40),
    ('sensor-002', 'humidity', 45, 0.8, 65, 85, 105, 50),
    ('sensor-003', 'pressure', 101000, 20, 102000, 106000, 112000, 100000),
)


def sample(t, device, metrics):
    return dict(op='sample', atMs=t, deviceId=device, metrics=metrics)


def normal():
    return [sample(t, device, {metric: base + ((t // 5000) % 10) * step})
            for t in range(0, 600001, 5000)
            for device, metric, base, step, *_ in PROFILES]


def anomalies():
    rows = []
    for device, metric, base, _, spike, warning, critical, stuck in PROFILES:
        rows.extend(sample(t, device, {metric: value}) for t, value in
                    ((0, base), (5000, spike), (10000, warning), (15000, critical)))
        rows.extend(sample(t, device, {metric: stuck})
                    for t in range(20000, 320001, 5000))
        rows.extend(sample(320000 + i * 400, device, {metric: stuck})
                    for i in range(1, 26))
    rows.sort(key=lambda row: row['atMs'])
    rows.extend([dict(op='tick', atMs=360000), dict(op='tick', atMs=360001)])
    return rows


def combined_normal():
    """One device sends three metrics in a single publication."""
    return [sample(t, 'sensor-combined', {
        metric: base + ((t // 5000) % 10) * step
        for _, metric, base, step, *_ in PROFILES
    }) for t in range(0, 600001, 5000)]


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('output', type=Path)
    out = parser.parse_args().output
    out.mkdir(parents=True, exist_ok=True)
    save(out / 'normal.jsonl', normal())
    save(out / 'anomalies.jsonl', anomalies())
