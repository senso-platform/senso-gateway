#!/usr/bin/env python3
"""Paced CPU/RSS/latency measurement on a synthetic 100-device stream."""
import argparse
import json
import subprocess
import time
from pathlib import Path


def run(exe, output, rate, seconds):
    root = Path(__file__).resolve().parents[1]
    config = json.loads((root/'config/demo.json').read_text())
    profile = config['devices']['sensor-001']
    config['devices'] = {f'sensor-{i:03}': profile for i in range(100)}
    folder = output / f'{rate}msg-per-sec'
    folder.mkdir(parents=True, exist_ok=True)
    cfg = folder/'config.json'
    cfg.write_text(json.dumps(config, indent=2))
    with (folder/'stderr.log').open('w') as err:
        with subprocess.Popen([str(exe), str(cfg), '-', str(folder/'events.jsonl'), str(folder/'metrics.json')], stdin=subprocess.PIPE, text=True, stderr=err) as proc:
            start = time.monotonic()
            for i in range(rate * seconds):
                deadline = start + i/rate
                time.sleep(max(0, deadline-time.monotonic()))
                row = dict(op='sample', atMs=i*1000//rate, deviceId=f'sensor-{i%100:03}', metrics={'temperature':20+(i//100%10)*.5})
                proc.stdin.write(json.dumps(row)+'\n')
                proc.stdin.flush()
            time.sleep(max(0,start+seconds-time.monotonic()))
            proc.stdin.close()
            if proc.wait()!=0:
                raise RuntimeError('detector failed; inspect stderr.log')
    result=json.loads((folder/'metrics.json').read_text())
    result.update(requestedRate=rate, requestedSeconds=seconds, deviceCount=100, driverWallSeconds=time.monotonic()-start)
    assert result['processed']==rate*seconds and result['rejected']==0 and result['emittedTotal']==0, result
    (folder/'benchmark.json').write_text(json.dumps(result,indent=2)+'\n')
    print(json.dumps(result,indent=2), flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('exe', type=Path)
    p.add_argument('--output', type=Path, default=Path('out/benchmark'))
    p.add_argument('--rate',type=int,choices=[20,100],required=True)
    p.add_argument('--seconds',type=int,default=60)
    a=p.parse_args()
    if not 5<=a.seconds<=3600: p.error('seconds must be 5..3600')
    run(a.exe.resolve(),a.output,a.rate,a.seconds)
