"""Exercise the read-only tuning archive and identifier filtering, without root."""
from pathlib import Path
import subprocess
import tarfile
import tempfile
import types
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / 'lpm-collect.sh'


class CollectorTest(unittest.TestCase):
    def test_restricted_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = subprocess.run(['bash', SCRIPT, '--tuning-only', '-o', tmp],
                                    capture_output=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stderr)
            path = Path(tmp) / 'lpm-tuning.tar.gz'
            self.assertEqual(path.stat().st_mode & 0o077, 0)
            with tarfile.open(path) as archive:
                files = {m.name: archive.extractfile(m).read() for m in archive if m.isfile()}
            self.assertEqual(set(files), {'lpm-tuning/' + name for name in (
                'README.txt', 'privacy.txt', 'collection.txt', 'tuning.tsv', 'tuning-system.txt', 'tuning-network.txt')})
            lines = files['lpm-tuning/tuning.tsv'].splitlines()
            self.assertEqual(lines[0], b'path\tstatus\tvalue')
            self.assertLessEqual(len(lines) - 1, 2048)
            self.assertIn(b'tuning_records=%d\n' % (len(lines) - 1), files['lpm-tuning/collection.txt'])
            for row in lines[1:]:
                field, status, value = row.split(b'\t')
                self.assertIn(status, (b'missing', b'unavailable', b'read', b'possibly-truncated'))
                self.assertNotRegex(field, rb'/(address|.*_key|serial|subsysnqn|wwid)$')
                if status in (b'missing', b'unavailable'):
                    self.assertFalse(value)
            for key in (b'fs/inotify/max_queued_events', b'fs/aio-max-nr', b'net/ipv4/tcp_tso_win_divisor',
                        b'vm/numa_stat', b'vm/zone_reclaim_mode', b'vm/min_slab_ratio', b'vm/min_unmapped_ratio',
                        b'net/core/dev_weight_rx_bias', b'net/core/dev_weight_tx_bias', b'net/ipv4/tcp_tso_rtt_log',
                        b'net/ipv4/tcp_rcvbuf_low_rtt', b'net/ipv4/tcp_pingpong_thresh', b'net/ipv4/tcp_backlog_ack_defer'):
                self.assertIn(b'/proc/sys/' + key + b'\t', files['lpm-tuning/tuning.tsv'])

    def test_incompatible_modes(self):
        result = subprocess.run(['bash', SCRIPT, '--tuning-only', '--gpu-active'], capture_output=True)
        self.assertEqual(result.returncode, 2)

    def test_privacy_filters(self):
        source = SCRIPT.read_text()
        def function(name):
            start = source.index('\n' + name + '() {')
            return source[start:source.index('\n}', start)+2] + '\n'
        body = function('interface_status') + '''
for path in /proc/sys/net/{core/netdev_rss_key,ipv4/tcp_fastopen_key} /proc/sys/vm/stat_refresh \\
    /sys/class/nvme/nvme0/{serial,subsysnqn} /sys/block/sda/device/wwid; do
    if interface_status "$path"; then exit 1; fi
done
interface_status /proc/sys/net/ipv4/tcp_fastopen || exit 1
'''
        subprocess.run(['bash', '-c', body], check=True)
        # scrub() does not know the serial lines of verbose lspci and of nvme-cli: neither may be collected.
        self.assertNotRegex(source, r'(?m)^\s*run (nvme|lspci\b.* -\w*v)')
        privacy = types.ModuleType('lpm_privacy')
        exec(source.split("<<'PY_PRIVACY' || exit 1\n", 1)[1].split('\nPY_PRIVACY\n', 1)[0], privacy.__dict__)
        text = privacy.scrub('Serial Number: sensitive\nsubnqn    : sensitive\n'
                             'UUID: 7f16d5e1-a8b2-4c71-a8c5-b8823f871001\n'
                             '00:11:22:33:44:55\nmodel: keep\n', [])
        for secret in ('sensitive', '7f16d5e1', '00:11:22:33:44:55'):
            self.assertNotIn(secret, text)
        self.assertIn('model: keep', text)


if __name__ == '__main__':
    unittest.main()
