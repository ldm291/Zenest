#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Prepare the local B-control checkpoint from the 153-event Glacier fixture."""
import csv
from pathlib import Path
import subprocess
import sys

def prepare(runner, rom, fixture, out):
    out.mkdir(exist_ok=False, parents=True)
    rows = list(csv.reader((fixture / 'GLACIER.CSV').read_text().splitlines()))
    start = 997505133
    finish = 1021000000
    for row in rows[2:]:
        if row[3] == 'buttons':
            row[4] = '2' if start <= int(row[2]) < start + 3500000 else '0'
    index = next(i for i,row in enumerate(rows) if row[2:4] == [str(start),'buttons'])
    def cut(name, data, end):
        n = sum(row[3]=='buttons' for row in data)
        with (out/name).open('x') as f:
            csv.writer(f,lineterminator='\n').writerows(rows[:2]+data+[[0,0,end,'end',n]])
        return n
    cut('before.csv',rows[2:index],start)
    press = [r for r in rows[index:] if int(r[2])<=finish]
    n = cut('press.csv',press,finish)
    expected = [('{' + r[2] + ',' + str(int(r[3]=='clock')) + ',' + r[4] + '},') for r in press]
    expected.append('{%d,2,%d},' % (finish,n))
    schedule=Path(__file__).resolve().parents[1]/'main/region_events.inc'
    if expected != schedule.read_text().splitlines()[1:]:
        raise ValueError('Input fixture differs from compiled board schedule')
    with (out/'before.log').open('xb') as f:
        subprocess.run([runner,rom,fixture/'GLACIER.CHK',out/'before.csv',out/'key.chk'],stdout=f,check=True)
    if not (out/'before.log').read_text().splitlines()[-1].startswith('end,997505133,997505133,'):
        raise ValueError('Checkpoint missed the required cycle')

if __name__=='__main__':
    if len(sys.argv)!=5:
        sys.exit('Usage: prepare_region.py THUMB_REPLAY GLACIER_ROM COUNTDOWN_DIR NEW_DIR')
    prepare(*(Path(x).resolve() for x in sys.argv[1:]))
