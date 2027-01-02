#!/usr/bin/env python3
"""Opt-in end-to-end test. The two hosts communicate only via Littlebear."""
import argparse
import queue
import shlex
import subprocess
import sys
import threading
import time
from contextlib import ExitStack
from pathlib import Path

# Run separately from the host so both ordinary writes and editor-style renames
# have to travel through the filesystem watcher. Never send new source to a peer.
EDIT = """
import sys
from pathlib import Path
path, field, before, after = sys.argv[1:]
p = Path(path)
text = p.read_text()
prefix = f'int {field}(void) {{ return '
if text.count(prefix + before + ';') != 1:
    raise ValueError('unexpected checkout')
text = text.replace(prefix + before, prefix + after)
if field == 'step':
    tmp = p.with_suffix('.tmp')
    tmp.write_text(text)
    tmp.replace(p)
else:
    p.write_text(text)
"""


class Peer:
    def __init__(self, stack, args, role, ssh=None):
        self.name = role
        self.ssh = shlex.split(ssh) if ssh else []
        self.lines = queue.Queue()
        self.files = {}
        self.value = 0
        self.source = None
        binary = args.remote_binary if ssh else args.binary
        self.process = subprocess.Popen(
            self.command([binary, args.address, str(args.port), role]),
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
        stack.callback(self.close)
        threading.Thread(target=self.read, daemon=True).start()
        _, self.key, self.directory = self.expect('ready')
        print(f'{role} checkout {self.directory}', flush=True)

    def command(self, argv):
        return self.ssh + [shlex.join(argv)] if self.ssh else argv

    def read(self):
        for line in self.process.stdout:
            self.lines.put(line.split())
        self.lines.put(None)

    def send(self, line):
        print(line, file=self.process.stdin, flush=True)

    def expect(self, event, *match):
        deadline = time.monotonic() + 20
        while True:
            try:
                row = self.lines.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty:
                raise TimeoutError(f'{self.name} waiting for {event} {match}, files {self.files}')
            if not row:
                raise RuntimeError(f'{self.name} exited while waiting for {event} {match}')
            if row[0] == 'file':
                self.files[row[1]] = row[2]
                if event == 'file' and row[1:] == list(match):
                    return row
                continue
            if event != 'ready':
                print(self.name, *row, flush=True)
            if row[:1 + len(match)] != [event, *match]:
                raise RuntimeError(f'{self.name} expected {event} {match}, got {row}')
            return row

    def file(self, branch, digits):
        if self.files.get(branch) != digits:
            self.expect('file', branch, digits)

    def frame(self, branch, digits):
        self.value += sum(map(int, digits))
        kind = 'reload' if self.source and self.source != digits else 'tick'
        self.expect('frame', branch, digits, str(self.value), kind)
        self.source = digits
        self.file(branch, digits)

    def edit(self, branch, field, digit):
        before = self.files[branch][0 if field == 'step' else 1]
        path = f'{self.directory}/{branch}.c'
        python = 'python3' if self.ssh else sys.executable
        subprocess.run(self.command([python, '-c', EDIT, path, field, before, digit]),
                       check=True, timeout=15, stdin=subprocess.DEVNULL)

    def checkout(self, branch):
        path = f'{self.directory}/{branch}.c'
        return subprocess.check_output(self.command(['cat', path]), timeout=15,
                                       stdin=subprocess.DEVNULL)

    def finish(self):
        self.send('quit')
        _, connections, batches, sent, received = self.expect('stats')
        if int(connections) < 2 or min(map(int, (batches, sent, received))) <= 0:
            raise RuntimeError('missing signed traffic or reconnect')
        if self.process.wait(timeout=5):
            raise RuntimeError('host failed')

    def close(self):
        try:
            self.process.stdin.close()
        except BrokenPipeError:
            pass
        try:
            self.process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.process.stdout.close()


def exercise(args):
    with ExitStack() as stack:
        a = Peer(stack, args, 'create')
        b = Peer(stack, args, 'join', args.ssh)
        a.send(b.key)
        b.send(a.key)

        def both(digits, branch='main'):
            a.frame(branch, digits)
            b.frame(branch, digits)

        both('10')
        a.send('tick')  # Give the two counters different state before any reload.
        a.frame('main', '10')
        a.edit('main', 'step', '2')
        both('20')
        b.edit('main', 'bonus', '3')
        both('23')

        for peer in (a, b):
            peer.send('offline')
            peer.expect('offline', 'connected=0')
        a.edit('main', 'step', '4')
        b.edit('main', 'bonus', '5')
        a.frame('main', '43')
        b.frame('main', '25')
        for peer in (a, b):
            peer.send('online')
            peer.expect('online')
        both('45')

        a.send('fork')
        for peer in (a, b):
            peer.file('trial', '45')
        a.send('use trial')
        a.frame('trial', '45')
        a.edit('trial', 'step', '6')
        a.frame('trial', '65')
        b.file('trial', '65')  # B is still on main. No frame should fire here.
        b.send('use trial')
        b.frame('trial', '65')
        b.edit('trial', 'step', '7')
        both('75', 'trial')
        a.send('use main')
        a.frame('main', '45')
        a.edit('main', 'bonus', '1')
        a.frame('main', '41')
        b.file('main', '41')
        b.send('use main')
        b.frame('main', '41')
        a.send('merge')
        a.expect('merged', 'main', 'trial')
        both('71')
        # Pausing publication leaves incoming synchronization active. Exercise
        # the inactive fork so any unexpected application frame fails the test.
        a.send('pause')
        a.expect('pause')
        a.edit('trial', 'step', '8')
        a.file('trial', '85')
        b.edit('trial', 'bonus', '6')
        b.file('trial', '76')
        a.file('trial', '86')
        a.send('share')
        a.expect('share')
        b.file('trial', '86')
        a.edit('trial', 'step', '7')
        a.file('trial', '76')
        b.file('trial', '76')
        b.edit('trial', 'bonus', '5')
        b.file('trial', '75')
        a.file('trial', '75')

        for branch, digits in [('main', '71'), ('trial', '75')]:
            source = a.checkout(branch)
            if source != b.checkout(branch):
                raise RuntimeError(f'{branch} checkouts differ')
            for field, value in zip(('step', 'bonus'), digits):
                if f'int {field}(void) {{ return {value}; }}'.encode() not in source:
                    raise RuntimeError(f'wrong {field} in {branch} checkout')
        for peer in (a, b):
            peer.send('private')
            peer.expect('private', 'pending')
            peer.expect('withdrawn')
        a.finish()
        b.finish()
        print(f'PASS  main=7+1  trial=7+5  local counts={a.value},{b.value}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('address', help='numeric address of a Littlebear relay')
    parser.add_argument('port', type=int)
    parser.add_argument('--binary', default=str(Path(__file__).resolve().parents[1] /
                                               'build/genesis_shared_counter'))
    parser.add_argument('--ssh', help='SSH command for the second host, e.g. "ssh -T user@linux"')
    parser.add_argument('--remote-binary', default='genesis_shared_counter')
    exercise(parser.parse_args())
