"""Read-only Centurion session recorder. Open the generated HTML in a browser."""
import argparse
import collections
import gzip
import html
import json
import os
from pathlib import Path
import platform
import re
import sqlite3
import subprocess
import tempfile
import time
import xml.etree.ElementTree as ET

SYS = Path('/sys')


def read(path):
    try:
        return path.read_text().strip()
    except (OSError, UnicodeError):
        return ''


def numeric(path):
    try:
        return int(read(path))
    except ValueError:
        return None


def sensors():
    result = {}
    chips = sorted((SYS / 'class/hwmon').glob('hwmon*'),
                   key=lambda p: read(p / 'name') == 'lenovo_wmi_other', reverse=True)
    for chip in chips:
        name = read(chip / 'name')
        device = chip / 'device'
        display = read(device / 'class').startswith('0x03')
        if display or name in ('amdgpu', 'nouveau', 'nvidia'):
            if not display or read(device / 'power/runtime_status') != 'active':
                continue
        for node in chip.glob('fan*_input'):
            label = node.name.split('_')[0]
            if name not in ('yogafan', 'lenovo_wmi_other'):
                label = f'{name}/{chip.resolve().parent.parent.name}/{label}'
            value = numeric(node)
            if value is not None:
                result.setdefault(label, value)
        for node in chip.glob('temp*_label'):
            label = read(node)
            if label in ('Tccd1', 'Tccd2', 'Tctl'):
                value = numeric(node.with_name(node.name.replace('_label', '_input')))
                if value is not None:
                    result[label] = value / 1000
    return result


def capabilities():
    caps = {'sensors': sorted(sensors()), 'profiles': read(SYS / 'firmware/acpi/platform_profile_choices')}
    for attr in (SYS / 'class/firmware-attributes').glob('*/attributes/*/min_value'):
        if attr.parents[2].name.startswith('lenovo-wmi-other'):
            caps[attr.parent.name] = [numeric(attr.parent / key) for key in
                                      ('min_value', 'max_value', 'scalar_increment')]
    return caps


def counters():
    result = {}
    for card in (SYS / 'class/drm').glob('card[0-9]*'):
        device = card / 'device'
        if not re.fullmatch(r'card\d+', card.name) or read(device / 'vendor') != '0x10de':
            continue
        if read(device / 'power/runtime_status') != 'active':
            continue
        pci = device.resolve().name
        try:
            data = subprocess.check_output(['nvidia-smi', '-i', pci, '-q', '-x'],
                                           timeout=4, stderr=subprocess.DEVNULL)
            for field in ET.fromstring(data).iter():
                if 'power_capping' in field.tag or 'thermal_slowdown' in field.tag:
                    match = re.fullmatch(r'(\d+) us', (field.text or '').strip())
                    if match:
                        result[f'{pci}/{field.tag}'] = int(match[1])
        except (OSError, subprocess.SubprocessError, ET.ParseError):
            continue
    return result


def batteries():
    for bat in sorted((SYS / 'class/power_supply').glob('*')):
        if read(bat / 'type') == 'Battery':
            yield [bat.name] + [read(bat / key) for key in (
                'capacity', 'energy_full', 'energy_full_design', 'cycle_count', 'charge_types', 'status')]


def graph(samples, temps):
    lines = []
    keys = sorted({k for row in samples for k in row if k.startswith('T') == temps})
    peak = max([1] + [row[k] for row in samples for k in keys if k in row])
    for index, key in enumerate(keys):
        color = f'hsl({index * 137 % 360},70%,38%)'
        points = ' '.join(f'{i*600/max(1,len(samples)-1):.1f},{98-row[key]*92/peak:.1f}'
                          for i, row in enumerate(samples) if key in row)
        lines.append(f'<p style="color:{color}">{html.escape(key)} ({samples[-1].get(key,"—")})</p>'
                     f'<svg viewBox="0 0 600 100" width="600"><polyline points="{points}" '
                     f'fill="none" stroke="{color}" stroke-width="2"/></svg>')
    return ''.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--share', action='store_true')
    mode.add_argument('--monitor', action='store_true')
    parser.add_argument('--interval', type=int, default=5)
    parser.add_argument('-o', type=Path, default=Path('.'))
    args = parser.parse_args()
    if args.interval < 1:
        parser.error('interval must be positive')
    kernel = platform.release()
    caps = capabilities()
    if args.share:
        # Only export enumerated capability fields. Never copy raw firmware or logs.
        safe = {k: v for k, v in caps.items() if k != 'sensors'}
        safe['sensors'] = sorted({name.split('/')[-1] for name in caps['sensors']
                                  if re.fullmatch(r'fan\d+|Tccd[12]|Tctl', name.split('/')[-1])})
        with tempfile.NamedTemporaryFile(dir=args.o, prefix='centurion-share-', suffix='.json.gz',
                                         delete=False) as raw:
            with gzip.GzipFile(fileobj=raw, mode='wb') as f:
                f.write(json.dumps(safe).encode())
            print(raw.name)
        return
    state = Path(os.getenv('XDG_STATE_HOME') or Path.home()/'.local/state') / 'centurion/monitor'
    state.mkdir(parents=True, exist_ok=True, mode=0o700)
    db = sqlite3.connect(state / 'history.sqlite')
    db.execute('create table if not exists boots(kernel text, caps text)')
    db.execute('create table if not exists battery(time integer, value text)')
    db.execute('begin immediate')
    last = db.execute('select kernel,caps from boots order by rowid desc limit 1').fetchone()
    if not last or last[0] != kernel or json.loads(last[1]) != caps:
        db.execute('insert into boots values (?,?)', (kernel,json.dumps(caps)))
    prior = db.execute('select kernel,caps from boots where kernel != ? order by rowid desc limit 1',
                       (kernel,)).fetchone()
    diff = {}
    if prior:
        old = json.loads(prior[1])
        diff = {k: [old.get(k),caps.get(k)] for k in old.keys() | caps.keys() if old.get(k)!=caps.get(k)}
    db.commit()
    samples = collections.deque(maxlen=120)
    previous = {}
    total = collections.Counter()
    outfile = state / f'session-{time.time_ns()}.html'
    print(outfile, flush=True)
    last_battery = None
    while True:
        samples.append(sensors())
        current = counters()
        for key in current.keys() & previous.keys():
            if current[key] >= previous[key]:
                total[key] += current[key] - previous[key]
        previous = current
        battery = json.dumps(list(batteries()))
        now = int(time.time())
        if battery != last_battery:
            db.execute('insert into battery values (?,?)', (now,battery))
            db.commit()
            last_battery = battery
        rows = db.execute('select datetime(time,"unixepoch"),value from battery order by rowid desc limit 100')
        history = '\n'.join(f'{stamp} {value}' for stamp,value in rows)
        report = ('<meta charset=utf-8><title>Centurion session</title><h1>Fan RPM</h1>'
                  + graph(samples, False) + '<h2>CPU °C</h2>' + graph(samples, True)
                  + '<h2>GPU limiting time (seconds this session)</h2><pre>'
                  + html.escape(json.dumps({k:v/1e6 for k,v in total.items()},indent=2) if total else 'Awaiting counters')
                  + '</pre><h2>Battery history (UTC)</h2>Device, %, full µWh, design µWh, cycles, modes, status<pre>'
                  + html.escape(history) + '</pre><h2>Kernel interface changes</h2><pre>'
                  + html.escape(f'{prior[0]} → {kernel}\n{json.dumps(diff,indent=2)}' if prior else 'First kernel baseline')
                  + '</pre>')
        tmp = outfile.with_suffix('.tmp')
        tmp.write_text(report)
        tmp.replace(outfile)
        time.sleep(args.interval)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        pass
