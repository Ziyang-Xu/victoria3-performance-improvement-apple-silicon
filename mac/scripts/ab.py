#!/usr/bin/env python3
"""Alternate configurations over one scene and check that every final save matches the unpatched game.

  ab.py SCENE --rounds 3 native old:V3PERF_OFF=pop_set new:

A configuration is NAME:ENV[+ENV...]. `native` runs without the library. The order is reversed in
every other round. DYLIB=FILE among the settings uses another build. Compare wall times only between
runs with a similar GHz. The clock is an average over all threads, so it also moves when a
configuration changes how many threads spin: never scale by it. `others` is how many cores other
programs kept busy meanwhile: leave out runs where it stands out.
Scenes live in .local/scenes.json, for example
  {"apr": {"save": ".local/saves/apr1897.v3", "start": "1897.4.3", "days": 26,
           "until": "1897.5.2", "autosave": "monthly"}}
A scene needs a save: every new game draws its own random seed, so two of them never match.
The first native save of a scene is kept as its reference; the others are deleted after the check.
Every run is appended to .local/ab.jsonl.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).parent))
from bench import LOCAL, ROOT  # noqa: E402
from compare_runs import CHUNK, final_save, only_portraits, without_clock  # noqa: E402


def digest(save):
    sha = hashlib.sha256()
    with without_clock(save) as f:
        while block := f.read(CHUNK):
            sha.update(block)
    return sha.hexdigest()


def run(scene_name, scene, name, env, dylib, extra):
    env, other = [e for e in env if not e.startswith('DYLIB=')], [e[6:] for e in env if e.startswith('DYLIB=')]
    if other:
        dylib = Path(other[0]).resolve(strict=True)
    command = [sys.executable, str(ROOT / 'mac/scripts/bench.py'), f'{scene_name}-{name}',
               '--save', ROOT / scene['save'], '--days', scene['days'], '--start', scene['start'],
               '--until', scene['until'], '--autosave', scene['autosave'], *extra]
    if content := scene.get('content'):
        command += ['--content', ROOT / content]
    if name != 'native':
        command += ['--dylib', dylib]
        for e in env:
            command += ['--env', e]
    for _ in range(2):
        done = subprocess.run([str(c) for c in command], capture_output=True, text=True)
        if done.returncode:
            sys.exit(done.stdout + done.stderr)
        folder = Path(re.match(r'(.*) pid=', done.stdout)[1])
        result = json.loads((folder / 'result.json').read_text())
        if result['ticks']:
            break
        # A loading tip of Victorian Century now and then crashes the game before the save is loaded.
        print(f'{folder.name} ended before its first tick', file=sys.stderr)
    if 'seconds' not in result:
        sys.exit(f'{folder} did not finish its window')
    save, reference = final_save(folder), LOCAL / f'reference/{scene_name}.v3'
    if not save:
        result['save'] = 'missing'
    elif not reference.exists():
        if name == 'native':
            reference.parent.mkdir(exist_ok=True)
            save.rename(reference)
        result['save'] = 'reference' if name == 'native' else 'no reference yet'
    elif digest(save) == digest(reference):
        result['save'] = 'identical'
        save.unlink()
    elif count := only_portraits(reference, save):
        result['save'] = f'identical but for {count} portraits'
        save.unlink()
    else:
        result['save'] = 'DIFFERENT'  # kept for inspection
    (folder / 'save games/input.v3').unlink()
    # A normal player run reports nothing; only shadow runs have a count to check.
    log = folder / 'v3perf.log'
    text = log.read_text(errors='replace') if log.exists() else ''
    result['mismatched'] = max(map(int, re.findall(r'mismatched=(\d+)', text)), default=0)
    result.update(scene=scene_name, env=env, folder=folder.name, at=time.strftime('%Y-%m-%d %H:%M'))
    with (LOCAL / 'ab.jsonl').open('a') as f:
        f.write(json.dumps(result) + '\n')
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('scene')
    p.add_argument('configurations', nargs='+')
    p.add_argument('--rounds', type=int, default=1)
    p.add_argument('--dylib', type=Path, default=ROOT / 'dist-mac/libv3perf.dylib')
    p.add_argument('--sample', type=int, default=0)
    o = p.parse_args()
    scene = json.loads((LOCAL / 'scenes.json').read_text())[o.scene]
    dylib = LOCAL / 'ab.dylib'  # rebuilding must not change what later rounds measure
    shutil.copyfile(o.dylib, dylib)
    configurations = [(name, [e for e in env.split('+') if e])
                      for name, _, env in (c.partition(':') for c in o.configurations)]
    results = {name: [] for name, _ in configurations}
    bad = False
    print(f'{"":<12}{"wall":>8}{"cpu":>8}{"instr/G":>9}{"GHz":>6}{"J":>7}{"W":>6}{"worst":>8}{"swap-in":>9}{"others":>8}  save')
    for i in range(o.rounds):
        for name, env in configurations if i % 2 == 0 else configurations[::-1]:
            r = run(o.scene, scene, name, env, dylib, ['--sample', o.sample] if o.sample else [])
            results[name].append(r)
            bad |= r['save'] in ('DIFFERENT', 'missing') or r['mismatched'] > 0
            print(f'{name:<12}{r["seconds"]:>8.2f}{r["cpu_s"]:>8.1f}{r["instructions_g"]:>9.1f}{r["ghz"]:>6.2f}{r["joules"]:>7.0f}{r["watts"]:>6.1f}'
                  f'{r["slowest_ticks"][0][0]:>8.2f}'
                  f'{r["swapped_in_mb"]:>7}MB{r["other_cpu_s"] / r["seconds"]:>7.1f}   {r["save"]}'
                  + (f'  {r["input_events"]} input events' if r['input_events'] else '')
                  + (f'  MISMATCHED {r["mismatched"]}' if r['mismatched'] else ''), flush=True)
    if o.rounds > 1:
        print('\nmedian')
        for name, rows in results.items():
            print(f'{name:<12}{statistics.median(r["seconds"] for r in rows):>8.2f}'
                  f'{statistics.median(r["cpu_s"] for r in rows):>8.1f}'
                  f'{statistics.median(r["instructions_g"] for r in rows):>9.1f}'
                  f'{"":>6}{statistics.median(r["joules"] for r in rows):>7.0f}')
    return bad


if __name__ == '__main__':
    sys.exit(main())
