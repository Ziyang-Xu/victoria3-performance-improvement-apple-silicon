#!/usr/bin/env python3
"""Where the wall clock goes: samples all threads of a benchmark at the same time.

A function that runs while nine other threads work costs a tenth of what one costs that everybody waits
for. So each instant is divided among the threads that work at that instant, and the shares below add up
to the whole time. "narrow" is the part with at most two threads at work: only that can be won in full.

  threads.py record SCENE [--dylib FILE]   run a scene of .local/scenes.json with the sampler
  threads.py steps SCENE [REGEX]           by step of the tick, or by callee of a function
  threads.py own SCENE [--narrow]          by innermost function, with its most frequent caller
  threads.py below SCENE REGEX             the calls below a function on all threads, as a tree
"""
import argparse
import bisect
import collections
import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).parent))
from bench import LOCAL, ROOT  # noqa: E402
from disasm import EXE  # noqa: E402

FOLDER = LOCAL / 'threads'
THREADS = ['*Session', 'Main', *(f'Task_{k} {i}' for k in ('P_N', 'P_BN') for i in (1, 2)), *(f'Task_N {i}' for i in range(3, 9)), 'Task_BN 3', 'Task_BN 4']
IDLE = re.compile('WaitForNewTask|CTaskThread3Run|RunTasks|psynch|ulock_wait|thread_switch|semaphore|mach_msg|sched_yield|swtch|nanosleep|'
                  'WaitImpl|WaitAndClear|kevent|TrySteal|__select')
PLUMBING = re.compile(r'ParallelFor|CJob|CStealTask|FuncRef|__func|__function|STaskItem|v3mac8parallel|v3mac7balance|CRandomLog|Callstack|^\?$')
STEP = re.compile(r'(\d+)(CTickTask_\w+)')


def record(o):
    FOLDER.mkdir(exist_ok=True)
    library, out = FOLDER / 'threads.dylib', FOLDER / f'{o.scene}.tsv'
    subprocess.run(['clang', '-O2', '-arch', 'arm64', '-dynamiclib', '-o', library, Path(__file__).with_suffix('.c')], check=True)
    out.unlink(missing_ok=True)
    env = {**os.environ, 'BENCH_LIBRARY': str(library)}
    settings = f'THREADS_OUT={out}+THREADS_ONLY={",".join(THREADS)}+THREADS_AFTER={o.after}+V3PERF_PACE_ALWAYS=1'
    subprocess.run([sys.executable, ROOT / 'mac/scripts/ab.py', o.scene, f'threads:DYLIB={o.dylib}+{settings}'], env=env, check=True)
    folder = max((LOCAL / 'runs').glob(f'{o.scene}-threads_*'), key=lambda p: p.stat().st_mtime)
    scene = json.loads((LOCAL / 'scenes.json').read_text())[o.scene]
    first = datetime.date(*map(int, scene['start'].split('.')))
    last = first + datetime.timedelta(scene['days'])
    ticks = [line.rsplit(',', 1) for line in (folder / 'ticks.csv').read_text().splitlines()]
    inside = [float(at) for day, at in ticks if f'{first} 00' <= day <= f'{last} 00']
    (FOLDER / f'{o.scene}.json').write_text(json.dumps([inside[0] * 1000, inside[-1] * 1000]))


class Samples:
    """The rounds of samples inside the window; each a list of (thread, functions from the innermost outwards)."""

    def __init__(self, scene):
        first, last = json.loads((FOLDER / f'{scene}.json').read_text())
        table = subprocess.run(['nm', '-arch', 'arm64', EXE], capture_output=True, text=True, check=True).stdout
        symbols = sorted((int(p[0], 16), p[2]) for p in map(str.split, table.splitlines()) if len(p) == 3 and p[1] in 'tT')
        self.starts, self.symbols = [a for a, _ in symbols], [n for _, n in symbols]
        threads, self.outside, self.known, rows = {}, {}, {}, []
        with (FOLDER / f'{scene}.tsv').open() as f:
            for kind, *p in (line.rstrip('\n').split('\t') for line in f):
                if kind == 'T':
                    threads[p[0]] = p[1]
                elif kind == 'A':
                    self.outside[p[0]] = p[1]
                elif first <= float(p[0]) <= last:
                    rows.append((p[1], p[2:]))
        self.rounds, seen = [[]], set()
        for thread, stack in rows:
            if thread in seen:
                self.rounds.append([])
                seen = set()
            seen.add(thread)
            self.rounds[-1].append((threads[thread], [self.name(a, i > 0) for i, a in enumerate(stack)]))
        self.demangled = {}

    def name(self, address, call):
        if (address, call) not in self.known:
            if address[0] == 'g':  # a return address may be the start of the next function
                result = self.symbols[bisect.bisect_right(self.starts, int(address[1:], 16) - (4 if call else 0)) - 1]
            else:
                result = self.outside.get(address[1:], '?')
            self.known[address, call] = result
        return self.known[address, call]

    def busy(self):
        """Per round the threads at work. The main thread counts only when it is alone: it turns while it waits."""
        for threads in self.rounds:
            at_work = [(t, s) for t, s in threads if t != 'Main' and not any(IDLE.search(n) for n in s[:3]) and not any('NPdxParticle2' in n for n in s)]
            yield threads, at_work or [(t, s) for t, s in threads if t == 'Main']

    def readable(self, names):
        self.demangled.update({n: n for n in names if n[0] in '(?'})  # not from the symbol table
        names = [n for n in names if n not in self.demangled]
        text = '\n'.join(re.sub('^_+Z', '_Z', n) for n in names)
        for n, plain in zip(names, subprocess.run(['c++filt', '-n'], input=text, capture_output=True, text=True).stdout.split('\n')):
            self.demangled[n] = re.sub(r'\(.*', '', plain.replace('(anonymous namespace)', '~').replace('std::__1::', ''))[:110]
        return self.demangled


def step_of(stack):
    for n in reversed(stack):
        if m := STEP.search(n):  # the digits before a name are its length
            return n[m.start(2):m.start(2) + int(m[1][-2:])]
    return '(picture)' if any('on_picture' in n for n in stack) else '(other)'


def callee(pattern):
    def of(stack):
        at = next((i for i in range(len(stack) - 1, -1, -1) if pattern.search(stack[i])), None)
        return None if at is None else next((n for n in stack[max(at - 1, 0)::-1] if at and not PLUMBING.search(n)), '(itself)')
    return of


def steps(o, samples):
    key = callee(re.compile(o.regex)) if o.regex else step_of
    share, narrow = collections.Counter(), collections.Counter()
    for _, at_work in samples.busy():
        for _, stack in at_work:
            if name := key(stack):
                share[name] += 1 / len(at_work)
                narrow[name] += (len(at_work) <= 2) / len(at_work)
    n, plain = len(samples.rounds), samples.readable(share)
    print(f'{100 * sum(share.values()) / n:6.2f}%  narrow {100 * sum(narrow.values()) / n:5.2f}%  all of these')
    for name, s in share.most_common(o.n):
        print(f'{100 * s / n:6.2f}%  narrow {100 * narrow[name] / n:5.2f}%  {plain[name]}')


def own(o, samples):
    share, callers = collections.Counter(), collections.defaultdict(collections.Counter)
    for _, at_work in samples.busy():
        if o.narrow and len(at_work) > 2:
            continue
        for _, stack in at_work:
            at = next((i for i, n in enumerate(stack) if n != '?'), 0)
            share[stack[at]] += 1 / len(at_work)
            callers[stack[at]][next((n for n in stack[at + 1:] if n != stack[at]), '?')] += 1 / len(at_work)
    top = share.most_common(o.n)
    plain = samples.readable({n for name, _ in top for n in (name, callers[name].most_common(1)[0][0])})
    for name, s in top:
        (caller, c), = callers[name].most_common(1)
        print(f'{100 * s / len(samples.rounds):6.2f}%  {plain[name]:<80} < {100 * c / s:3.0f}% {plain[caller]}')


def below(o, samples):
    pattern, share = re.compile(o.regex), collections.Counter()
    for _, at_work in samples.busy():
        for _, stack in at_work:
            at = next((i for i in range(len(stack) - 1, -1, -1) if pattern.search(stack[i])), None)
            path = ()
            for n in [n for n in stack[at::-1] if not PLUMBING.search(n)][:o.depth] if at is not None else []:
                if not path or n != path[-1]:
                    path += (n,)
                    share[path] += 1 / len(at_work)
    plain = samples.readable({n for path in share for n in path})

    def show(path):
        percent = 100 * share[path] / len(samples.rounds)
        if percent >= o.least:
            print(f'{percent:6.2f}% {"  " * (len(path) - 1)}{plain[path[-1]]}')
            for p in sorted((p for p in share if p[:-1] == path), key=share.get, reverse=True):
                show(p)
    for path in sorted((p for p in share if len(p) == 1), key=share.get, reverse=True):
        show(path)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = p.add_subparsers(dest='command', required=True)
    for name, call in (('record', record), ('steps', steps), ('own', own), ('below', below)):
        c = commands.add_parser(name)
        c.set_defaults(call=call)
        c.add_argument('scene')
        if name == 'record':
            c.add_argument('--dylib', type=Path, default=ROOT / 'dist-mac/libv3perf.dylib')
            c.add_argument('--after', type=int, default=15000, help='milliseconds until the first sample; the save should not be loaded yet')
        elif name == 'below':
            c.add_argument('regex', help='of the mangled name')
            c.add_argument('--least', type=float, default=0.1, help='percent')
            c.add_argument('--depth', type=int, default=8)
        else:
            c.add_argument('-n', type=int, default=30)
            c.add_argument('--narrow', action='store_true') if name == 'own' else c.add_argument('regex', nargs='?')
    o = p.parse_args()
    o.call(o) if o.command == 'record' else o.call(o, Samples(o.scene))


if __name__ == '__main__':
    main()
