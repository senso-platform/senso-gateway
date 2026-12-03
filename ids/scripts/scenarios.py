#!/usr/bin/env python3
"""Reproducible synthetic data; timestamps in monotonic milliseconds."""
import json
from pathlib import Path


def sample(t, v, device='sensor-001'):
    return dict(op='sample', atMs=t, deviceId=device, metrics={'temperature': v})


def normal():
    return [sample(t, 20 + ((t // 5000) % 10) * .5) for t in range(0, 600001, 5000)]


def anomalies():
    rows = [sample(0, 20), sample(5000, 35), sample(10000, 85), sample(15000, 120)]
    rows += [sample(t, 40) for t in range(20000, 320001, 5000)]
    rows += [sample(320000 + i * 400, 40) for i in range(1, 26)]
    rows += [dict(op='tick', atMs=360000), dict(op='tick', atMs=360001)]
    return rows


def save(path, rows):
    Path(path).write_text(''.join(json.dumps(r) + '\n' for r in rows), encoding='utf-8')


if __name__ == '__main__':
    import argparse
    p = argparse.ArgumentParser()
    p.add_argument('output', type=Path)
    out = p.parse_args().output
    out.mkdir(parents=True, exist_ok=True)
    save(out / 'normal.jsonl', normal())
    save(out / 'anomalies.jsonl', anomalies())
