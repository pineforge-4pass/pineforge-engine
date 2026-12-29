"""Orders that have not arrived: what a run says of them, and which of them `redeliver` sends.

native_live_undelivered.py <pineforge-live> <native-live-example> [<another pineforge-live>]
(native_live_routing_e2e.py plays it at its end, without the third argument)

A receiver of its own stands in the broker's place for each scene. It writes down what arrives, answers
each order as the scene wants it, takes some milliseconds for it, another time for each, and never keeps a
connection. Orders are named by their number, `sequence`. With a third argument, the program of an earlier
release, three more scenes play both programs on one ledger.

The bars lie in the days to come, for a live run gets prices from behind its start. Orders out of older prices are named
and wait: scenes of their own begin some hours ago.
"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import pty
import re
import resource
import shlex
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

runner, library = (str(Path(name).resolve()) for name in sys.argv[1:3])
AT_THE_END = str(Path(library).with_name('issue_1165_live_stream_end_strategy.so'))   # its exit comes when the day's last bar ends
earlier = str(Path(sys.argv[3]).resolve()) if len(sys.argv) > 3 else None
PAUSE = 'PINEFORGE_LIVE_START_PAUSE_SECONDS'   # for the tests that play old prices: here the program is as everybody has it
environment = {name: value for name, value in os.environ.items() if name != PAUSE} | {'UNDELIVERED_HMAC': 'a-made-up-word'}
STEPS = 'https://github.com/pineforge-4pass/pineforge-engine/issues/1810'
BAR, DAY = 180_000, 86_400_000
TO_COME = (int(time.time() * 1000) // DAY + 2) * DAY


def now():
    return int(time.time() * 1000)


def hours_ago(hours):
    return (now() - hours * 3_600_000) // BAR * BAR


class Receiver:
    """`plan` has the answers for some numbers, one after the other, the last one for good; `every` has the rest's.
    An answer is a status, 'cut' (the connection ends without one), 'hold' (none until `free` is set) or 'half'
    (200, and then nothing more). With `keeps` it leaves its connections open behind an answer, as most web servers do."""

    def __init__(self):
        self.keeps, self.plan, self.every, self.free, self.lock = False, {}, 204, threading.Event(), threading.Lock()
        self.wire = []      # (number, answer), as they arrive
        self.times = []     # and when
        self.taken = []     # the numbers that were answered with 200 to 299
        self.traded = []    # what a program that remembers nothing has done: the bar's time and the leg, once for each arrival
        self.identities = {}
        owner = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'

            def do_POST(self):
                action = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
                number = action['sequence']
                with owner.lock:
                    answers = owner.plan.get(number) or [owner.every]
                    answer = answers.pop(0) if len(answers) > 1 else answers[0]
                    owner.wire.append((number, answer))
                    owner.times.append(time.monotonic())
                    owner.traded.append((action['timestamp'], action['order']['leg']))
                    owner.identities.setdefault(number, set()).add((action['event_id'], self.headers['Idempotency-Key']))
                    taken = isinstance(answer, int) and 200 <= answer < 300
                    count, free = len(owner.wire), owner.free
                self.close_connection = not (owner.keeps and isinstance(answer, int))
                if answer == 'half':
                    with owner.lock:
                        owner.taken.append(number)
                    self.send_response(200)
                    self.send_header('Content-Length', '5')
                    self.end_headers()
                if answer in ('hold', 'half'):
                    free.wait()
                if not isinstance(answer, int):
                    self.connection.shutdown(socket.SHUT_RDWR)
                    return
                time.sleep((number * 7919 + count * 31) % 23 / 1000)
                if taken:
                    with owner.lock:
                        owner.taken.append(number)
                try:
                    self.send_response(answer)
                    self.send_header('Content-Length', '0')
                    if self.close_connection:
                        self.send_header('Connection', 'close')
                    self.end_headers()
                except OSError:
                    pass

            def log_message(self, *args):
                pass

        self.server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.server.handle_error = lambda *args: None
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.url = f'http://127.0.0.1:{self.server.server_port}/orders'

    def well(self):
        """From here on it takes all."""
        with self.lock:
            self.plan, self.every = {}, 204
            free, self.free = self.free, threading.Event()
        free.set()

    def since(self, mark):
        with self.lock:
            return self.taken[mark:]


class Screen:
    """What one run says, as it comes: on a terminal, or behind a pipe as in a container or with `| tee`."""

    def __init__(self, terminal):
        self.bytes, self.parts = b'', []
        self.reads, self.writes = pty.openpty() if terminal else os.pipe()
        self.reader = threading.Thread(target=self.read, daemon=True)

    def read(self):
        part = b'begun'
        while part:
            try:
                part = os.read(self.reads, 65536)
            except OSError:   # a terminal says so when the run has ended
                part = b''
            self.bytes += part
            self.parts.append((time.monotonic(), len(self.bytes)))
        os.close(self.reads)

    def text(self):
        return self.bytes.decode().replace('\r\n', '\n')

    def when(self, text):
        """The time at which this stood there for the first time."""
        return next(at for at, length in self.parts if text.encode() in self.bytes[:length])


class Scene:
    """One ledger in a folder of its own, with the runs that go on with it."""

    def __init__(self, root, name, routes=None, program=runner, begins=TO_COME, chart=('--script-tf', '3', '--mode', 'bars'),
                 strategy=library, feed='-'):
        self.folder, self.program, self.first, self.bars, self.process, self.says = root / name, program, 0, 0, None, None
        self.begins, self.chart, self.trades, self.strategy, self.feed = begins, chart, 0, strategy, feed
        self.folder.mkdir()
        self.receiver = Receiver()
        (self.folder / 'warmup.csv').write_text(f'timestamp,open,high,low,close,volume\n{begins},100,101,99,100,4\n')
        self.ledger = 'orders.sqlite3'
        self.options = ['--webhook-url', self.receiver.url]
        if routes:
            # A try has time enough on a slow machine, too. Scenes in which one has to run out of time name their own.
            delivery = {'max_in_flight': 1, 'connect_timeout_ms': 60_000, 'total_timeout_ms': 60_000, 'transport_retries': 0,
                        'retry_backoff_ms': []}
            document = {'schema_version': 1, 'default_target': 'main', 'rules': [],
                        'targets': {'main': {'url': self.receiver.url, 'secret_env': 'UNDELIVERED_HMAC'}}, 'delivery': delivery}
            changes = dict(routes)
            delivery.update(changes.pop('delivery', {}))
            document.update(changes)
            (self.folder / 'routes.json').write_text(json.dumps(document))
            self.options = ['--webhook-routes', 'routes.json']

    def query(self, sql):
        """Reads the ledger beside the run that writes it."""
        begun = time.monotonic()
        while True:
            try:
                with closing(sqlite3.connect(f'file:{self.folder / self.ledger}?mode=ro', uri=True, timeout=0)) as book:
                    return book.execute(sql).fetchall()
            except sqlite3.OperationalError:
                if time.monotonic() - begun > 60:   # there is none
                    raise
                time.sleep(0.01)

    def line(self, *more, program=None, feed=None):
        return [program or self.program, 'run', '--strategy', self.strategy, '--warmup', 'warmup.csv', *self.chart,
                '--symbol', 'TEST:MOCK', '--feed', feed or self.feed, '--allow-insecure-http', '--ledger', self.ledger,
                '--from-input', str(self.bars), *self.options, *more]

    def begin(self, *more, program=None, terminal=False, pause=None, signals=True):
        """The same line again goes on with the ledger. Where an order may come twice by it, it waits its thirty seconds.
        `pause` shortens them; with 0 nothing waits, as if the prices had come when they were new."""
        self.says = Screen(terminal)
        self.process = subprocess.Popen(
            self.line(*more, program=program), cwd=self.folder, env=environment | ({} if pause is None else {PAUSE: str(pause)}),
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.says.writes, text=True, restore_signals=signals)
        os.close(self.says.writes)
        self.says.reader.start()
        return self

    def bar(self, k):
        return {'ts_open': self.begins + k * BAR, 'o': 100 + k % 5, 'h': 106, 'l': 99, 'c': 101 + k % 5, 'v': 4}

    def row(self):
        self.bars += 1
        return json.dumps({'type': 'bar', 'bar': self.bar(self.first + self.bars)})

    def tick(self, at):
        self.trades += 1
        return {'type': 'tick', 'ts': at, 'seq': self.trades, 'price': 101, 'qty': 1}

    def trade(self, *times):
        """Single trades, each with a time of its own."""
        for at in times:
            self.bars += 1
            self.process.stdin.write(json.dumps(self.tick(at)) + '\n')
        self.process.stdin.flush()

    def trades_in_one_line(self, *times):
        self.bars += 1
        self.process.stdin.write(json.dumps([self.tick(at) for at in times]) + '\n')
        self.process.stdin.flush()

    def another_ledger(self, name):
        """The same line with another ledger's name: the feed hands in once more what it has handed in."""
        self.ledger, self.bars, self.trades = name, 0, 0

    def anew(self):
        """Steps 3 and 5 of the list: a new history that ends with the last bar that the run has had, and a new ledger."""
        with (self.folder / 'warmup.csv').open('a') as history:
            for k in range(self.first + 1, self.first + self.bars + 1):
                history.write(','.join(map(str, self.bar(k).values())) + '\n')
        self.first, self.bars, self.ledger = self.first + self.bars, 0, 'anew.sqlite3'

    def orders(self, count):
        """Feeds bars until the ledger holds so many orders: the strategy trades on every second bar."""
        while self.bars < 2 * count:
            self.process.stdin.write(self.row() + '\n')
        self.process.stdin.flush()
        self.holds(count)

    def holds(self, count):
        """Waits until the ledger holds so many orders."""
        wait_for(lambda: self.process.poll() is not None or
                 self.query('SELECT COUNT(*) FROM events WHERE payload LIKE \'%"event":"order_action"%\'') == [(count,)])

    def sees(self, text):
        """Waits until this stands on the screen, and two seconds more, in which nothing may leave."""
        wait_for(lambda: self.process.poll() is not None or text in self.says.text())
        mark = len(self.receiver.wire)
        time.sleep(2)
        assert self.process.poll() is None and len(self.receiver.wire) == mark, self.says.text()

    def answered(self, *numbers):
        """Waits until each of these orders has a finished attempt."""
        done = 'SELECT DISTINCT e.payload FROM delivery_log d JOIN events e USING(event_id) WHERE phase=\'completed\''
        wait_for(lambda: self.process.poll() is not None or
                 set(numbers) <= {json.loads(payload)['sequence'] for payload, in self.query(done)})

    def end(self, how, code=0):
        """The run ends by an error, by Ctrl-C, by `docker stop`, by `kill -9`, or by itself: because its input does, or its
        ledger is full. Gives its words."""
        if how == 'error':
            self.process.stdin.write('malformed\n')
        elif how == 'ctrl-c':
            self.process.send_signal(signal.SIGINT)
        elif how == 'docker stop':
            self.process.terminate()
        elif how == 'kill':
            self.process.kill()
        self.summary, _ = self.process.communicate()
        self.says.reader.join()
        self.screen = self.says.text()
        assert self.process.returncode == code, (self.process.returncode, self.summary, self.screen)
        assert self.begins != TO_COME or not named(self.screen), self.screen   # no word of old orders where there are none
        return words(self.screen)

    def book(self):
        """All that the ledger holds of inputs, orders, attempts and requests."""
        return {table: self.query(f'SELECT * FROM {table} ORDER BY rowid') for table in (
            'inputs', 'events', 'delivery_log', 'delivery_state', 'delivery_targets', 'redelivery_requests')}

    def ask(self, *arguments, code=0, program=None, folder=None, target='main'):
        """`redeliver` on this ledger."""
        command = [program or runner, 'redeliver', '--ledger', self.ledger, '--deployment', self.deployment(),
                   '--target', target if '--webhook-routes' in self.options else 'default', *arguments]
        done = subprocess.run(command, cwd=folder or self.folder, env=environment, capture_output=True, text=True)
        assert done.returncode == code, (arguments, done.returncode, done.stdout, done.stderr)
        return done

    def status(self, program=None):
        """The words of `status`. What a program reads of it stays as it was."""
        done = subprocess.run([program or self.program, 'status', '--ledger', self.ledger], cwd=self.folder,
                              env=environment, capture_output=True, text=True)
        assert done.returncode == 0, (done.stdout, done.stderr)
        assert set(json.loads(done.stdout)) == {'schema_version', 'targets', 'actions', 'ledger_storage'}, done.stdout
        self.counted = re.sub(r'"ledger_storage":\{[^}]*\}', '', done.stdout)
        return done.stderr.splitlines()

    def days_ago(self, days):
        """As if all that has been tried so far had been tried so many days earlier. Gives the day of what failed."""
        with closing(sqlite3.connect(self.folder / self.ledger)) as book:
            rule, = book.execute("SELECT sql FROM sqlite_master WHERE name='delivery_log_no_update'").fetchone()
            book.execute('DROP TRIGGER delivery_log_no_update')
            book.execute('UPDATE delivery_log SET started_at=started_at-?,ended_at=ended_at-?', 2 * (days * 86_400_000,))
            book.execute(rule)
            when, = book.execute("SELECT ended_at FROM delivery_log WHERE success=0 AND phase='completed'").fetchone()
            book.commit()
        return datetime.fromtimestamp(when / 1000, timezone.utc).strftime('%Y-%m-%d')

    def type(self, line, code=0):
        """A line of the screen, typed as it stands there."""
        done = subprocess.run(['sh', '-c', line], cwd=self.folder, env=environment, capture_output=True, text=True)
        assert done.returncode == code, (line, done.returncode, done.stdout, done.stderr)
        return done

    def numbers(self, line):
        """The orders that a line with `actions` shows."""
        return [json.loads(order)['sequence'] for order in self.type(line).stdout.splitlines()]

    def deployment(self):
        return self.query('SELECT identity FROM metadata')[0][0]

    def typed_ledger(self):
        return self.ledger if ' ' not in self.ledger else "'" + self.ledger.replace("'", "'\\''") + "'"

    def command(self, first, target=None):
        """The line that the screen has to name."""
        target = target or ('main' if '--webhook-routes' in self.options else 'default')
        return (f'{self.program} redeliver --ledger {self.typed_ledger()} --deployment {self.deployment()} '
                f'--target {target} --undelivered-only --from {first}')

    def shows(self, first, one=False):
        """The two lines on what these orders are; `first` is the place of the first one that the facts name."""
        return [f'The next line shows what {"this order is" if one else "these orders are"}, and sends nothing:',
                f'{self.program} actions --ledger {self.typed_ledger()} --after {first - 1}']


def wait_for(there):
    """Until it is there. What a slow machine needs is seconds; what hasn't come behind five minutes never will."""
    begun = time.monotonic()
    while not there():
        assert time.monotonic() - begun < 300, 'waited five minutes for what never came'
        time.sleep(0.01)


def named(screen):
    """The groups of old orders that the screen names: how many, and the seconds that they wait."""
    return [(int(count), int(seconds)) for count, seconds in re.findall(
        r"notice: (\d+) (?:more )?orders? comes? from before this start, .*leaves? in (\d+) seconds?, at today's price, and no new "
        r'order leaves ahead of (?:it|them)\.', screen)]


def words(screen):
    """The screen without the log's lines and without what the runner says of other things."""
    told = [line for line in screen.splitlines() if not line.startswith(('{', 'pineforge-live: '))]
    # Every screen of every scene: whoever goes by it word for word meets the half that goes wrong ahead of any line that
    # sends and of any "start again". Old orders alone have a condition of their own in front of theirs.
    warned = False
    for before, line in zip(['', *told], told):
        warned = DANGER in line or LATE_DANGER in line or warned and not re.match(r'\d+ (older )?orders? |Numbers? ', line)
        sends = ' redeliver ' in line or line.startswith(REST)
        assert warned or not sends or before.startswith('If you have settled ') or line.startswith('If you have settled '), told
    return told


def counts(done):
    return json.loads(done.stdout)


NO_YES = " Your program hasn't answered it with a yes; it may have had it all the same."
NO_YES_FOR_THEM = " Your program hasn't answered them with a yes; it may have had them all the same."
NEVER = '{} orders never left: they leave by themselves when you start the same line again, at one moment, and can arrive in another order.'
VAIN = '{} orders were tried in vain and do NOT leave by themselves: numbers {}.' + NO_YES_FOR_THEM
ONE_VAIN = '1 order was tried in vain and does NOT leave by itself: number {}.' + NO_YES
ON_ITS_WAY = 'Number {} was on its way when the run stopped: it may have arrived, and it leaves once more when you start the same line again.'
OLD_ALONE = '1 older order was tried in vain and does NOT leave by itself: number {} ({}).' + NO_YES
OLD_TOO = '1 older order was tried in vain, too: number {} ({}).' + NO_YES
ANEW = f'look into your account, and begin anew by steps 3 and 5 under "Before you name an address for the orders" on {STEPS}'
HAD = 'a number of the same run (its "deployment") that it has had'
DANGER = f"If your program doesn't leave out {HAD}, acts on each message as it comes, or if you have settled one of these by hand, "
LATE_DANGER = (f"If your program doesn't leave out {HAD}, acts on each message as it comes, or if another ledger has sent one of these "
               'or you have settled it by hand, ')
NOT_AGAIN = f"{DANGER}don't start this ledger again: {ANEW}"
NOT_THAT = f"{DANGER}don't start this ledger again and send nothing from it: {ANEW}"
STOP_IT = f'{DANGER}stop this run (Ctrl-C), {ANEW}'
PRESS_NOW = f'{DANGER}press Ctrl-C now, {ANEW}'
LATE_PRESS_NOW = f"{LATE_DANGER}press Ctrl-C now. Then type that ledger's name, or {ANEW}"
# A price's age and time, as the screen has them.
PRICE = r'a price that is \d+ (?:second|minute|hour|day)s? old \(\d{4}-\d\d-\d\d \d\d:\d\d, UTC\)'
THEM = [f"pineforge-live: notice: if another ledger has sent them already, or if they are too late for you, press Ctrl-C now: none of them "
        f"has left. Then type that ledger's name. Or begin with a history up to now: {ANEW}",
        'pineforge-live: notice: if you know them, as from step 4 there, and want them, let it run.']
IT = [f"pineforge-live: notice: if another ledger has sent it already, or if it is too late for you, press Ctrl-C now: it hasn't left. "
      f"Then type that ledger's name. Or begin with a history up to now: {ANEW}",
      'pineforge-live: notice: if you know it, as from step 4 there, and want it, let it run.']
# Behind a later group the right ledger's name alone heals nothing any more.
LATER_ONES = ('pineforge-live: notice: if another ledger has sent them already, or if they are too late for you, press Ctrl-C now: none of '
              f'these has left, but those that were named before can have. So {ANEW}')
LATER_ONE = ('pineforge-live: notice: if another ledger has sent it already, or if it is too late for you, press Ctrl-C now: it '
             f"hasn't left, but those that were named before can have. So {ANEW}")
NEW_LEDGER = ('pineforge-live: notice: {} is a new ledger. Before its first order leaves, your account has to hold what the strategy holds '
              'by your history: {}.')
ANOTHER = 'If you meant another ledger, type its name: nothing has left from this one.'
A_NEW_ONE = f'With an address for your orders a new ledger alone sends every one of them since the end of your history once more: {ANEW}'
OUT_ALREADY = f'What leaves now is out by the time you read this. {STOP_IT}'
REST = 'Only if none of this is so (it waits for a missing number and leaves out one that it has had), '
JUST_START = f'{REST}just start the same line again.'
STOP_TYPE_START = 'stop this run (Ctrl-C), type the next line, then start it again'
ONCE_MORE = "sends once more what your program hasn't answered with a yes, one after the other, at today's price:"
TYPE_THIS = f'{REST}type this before you start again. It {ONCE_MORE}'
STOP_AND_TYPE = f'{REST}{STOP_TYPE_START}. The line {ONCE_MORE}'
WITHOUT_THE_OLD_ONE = 'That line leaves out the older one. If your program still waits for it, write --from {} there.'
OLD_SETTLED = ('If you have settled it by hand and your program goes on without it, leave it. '
               "If you haven't, and your program still waits for it")
ONE_NEVER = '1 order never left: it leaves by itself {}.'
SETTLED = f"If you have settled it by hand, don't start this ledger again: {ANEW}"
SETTLED_NOW = f'What leaves now is out by the time you read this. If you have settled it by hand, stop this run (Ctrl-C), {ANEW}'
HAS_TO = (f'pineforge-live: notice: your program has to act on the orders in the order of their "sequence", to leave out {HAD}, also '
          'after a restart of its own, and to answer each one with a yes (200 to 299) within {}.')
GIVEN_UP = ('pineforge-live: number {} got {} and does not leave again by itself. Your program may have had it. Look into your account '
            'now, wait half a minute, or as long as your program and your broker can need, and look once more.')
WITHOUT = 'pineforge-live: notice: without an answer in that time '
# The heading stands just so at the top of the list. Whoever changes it here has to change it there, and the other way round.
ONLY_ONCE = (WITHOUT + "the same order leaves again, up to {} times in all. If your program can't leave out a number: how each order is "
             'sent only once, and what you give up for it, stands under "Your program can\'t leave out a number that it has had?" at '
             f'the top of {STEPS}')
NONE_MISSING = 'No order is missing.'
OTHER_LINE = ('pineforge-live: native ledger deployment identity or schema mismatch (including webhook routing, and one-minute input under '
              'a coarser chart); this ledger was begun with another history file, address, routes file, input or other option, or with '
              'another build of the strategy (compiled again counts, too). If you changed that by mistake, put it back, to the letter, '
              'and start the old line again. If you want the change, begin anew')
OLDEST = ("a much older version wrote this ledger, and it can't be read like this. A run with it brings it up to date, and thirty seconds "
          "behind its start it sends whatever hasn't been taken")
GOING_ON ="A run is going on with this ledger. Ask again when it is stopped: then this says which orders haven't arrived."
TRADES = ('--script-tf', '3', '--mode', 'ticks')
SCENES = []


def scene(play):
    SCENES.append(play)
    return play


@scene
def an_error_stops_the_run(root):
    """Six taken, one tried in vain, one cut off on its way, two that never left. The named line sends these four, each once."""
    s = Scene(root, 'error', routes={'delivery': {'connect_timeout_ms': 6000, 'total_timeout_ms': 6000}}).begin()
    s.orders(6)
    s.answered(*range(1, 7))
    s.receiver.every = 'hold'
    s.orders(10)
    wait_for(lambda: len(s.receiver.wire) == 7)
    time.sleep(3)   # Behind the error the run sends for as long as one try may take: 7 reaches its limit, then 8 leaves.
    told = s.end('error', 1)
    assert s.receiver.taken == [1, 2, 3, 4, 5, 6]
    assert told == ['Target main:', NEVER.format(2), ON_ITS_WAY.format(8), ONE_VAIN.format(7), *s.shows(7), NOT_THAT, TYPE_THIS,
                    s.command(7)], told
    reason = [line for line in s.screen.splitlines() if line.startswith('pineforge-live: ')][-1]
    assert reason.endswith('; 3 actions not sent'), reason
    s.receiver.well()
    assert counts(s.type(told[-1])) == {'selected': 4, 'delivered': 4, 'failed': 0, 'pending': 0}
    assert s.receiver.taken == list(range(1, 11))
    assert words(s.type(told[-1]).stderr) == [] and s.receiver.taken == list(range(1, 11))
    s.begin()
    assert s.end('input') == [NONE_MISSING] and s.receiver.taken == list(range(1, 11))


@scene
def ctrl_c_gives_up_a_second_try(root):
    """The connection is cut for number 3 and Ctrl-C comes ahead of its second try. Both ends and the next start say so."""
    s = Scene(root, 'ctrl c')   # a folder and a ledger with a space: the line can be typed all the same
    s.ledger = "my orders' book.sqlite3"
    s.receiver.plan = {3: ['cut']}
    s.begin()
    s.orders(4)
    s.answered(1, 2, 3, 4)
    told = s.end('ctrl-c')
    assert json.loads(s.summary)['inputs_committed'] == 8
    end = [ONE_VAIN.format(3), *s.shows(3, one=True), NOT_THAT, TYPE_THIS, s.command(3)]
    assert told == end, told
    s.receiver.well()
    s.begin()
    s.orders(6)
    s.answered(5, 6)
    told = s.end('ctrl-c')
    assert sorted(s.receiver.taken) == [1, 2, 4, 5, 6], s.receiver.taken
    start = [ONE_VAIN.format(3), *s.shows(3, one=True), STOP_IT, STOP_AND_TYPE, s.command(3)]
    assert told == [*start, *end], told
    assert s.numbers(told[2]) == [3, 4, 5, 6] and len(s.receiver.taken) == 5
    assert counts(s.type(start[-1])) == {'selected': 1, 'delivered': 1, 'failed': 0, 'pending': 0}
    assert s.receiver.taken[-1] == 3
    s.begin()
    assert s.end('input') == [NONE_MISSING] and len(s.receiver.taken) == 6


@scene
def cut_off_on_its_way(root):
    """Ctrl-C while the receiver works on 1 and 2: they can have arrived, and they come once more by themselves."""
    s = Scene(root, 'on-its-way')
    s.receiver.every = 'hold'
    s.begin()
    s.orders(2)
    wait_for(lambda: len(s.receiver.wire) == 2)
    told = s.end('ctrl-c')
    assert told == ['Numbers 1 and 2 were on their way when the run stopped: they may have arrived, and they leave once '
                    'more when you start the same line again.', *s.shows(1), NOT_AGAIN, JUST_START], told
    s.receiver.well()
    s.begin()
    s.answered(1, 2)
    told = s.end('input')
    assert told == ['Numbers 1 and 2 were on their way when the last run stopped: they may have arrived, and they leave '
                    'once more in 30 seconds. Ctrl-C keeps them back.', *s.shows(1), PRESS_NOW, NONE_MISSING], told
    assert sorted(s.receiver.taken) == [1, 2] and all(len(same) == 1 for same in s.receiver.identities.values())


@scene
def a_receiver_that_forgets(root):
    """It writes down what comes and remembers nothing: an order that comes twice is traded twice. An exit is on its way at
    Ctrl-C and has arrived. Whoever goes by the screen from its top gets no order twice; whoever begins the same line all
    the same reads it there, and has thirty seconds."""
    s = Scene(root, 'forgets').begin()
    s.orders(3)
    s.answered(1, 2, 3)
    s.receiver.every = 'hold'
    s.orders(4)
    wait_for(lambda: s.receiver.wire[-1] == (4, 'hold'))
    end = s.end('ctrl-c')
    assert end == [ON_ITS_WAY.format(4), *s.shows(4, one=True), NOT_AGAIN, JUST_START] == s.status(), end
    s.receiver.well()
    before, mark = s.book(), len(s.receiver.wire)
    # The first line that can be typed shows what it was, to be looked for in the account, and sends nothing.
    shown = [json.loads(line) for line in s.type(end[2]).stdout.splitlines()]
    assert [(row['sequence'], row['order']['leg']) for row in shown] == [(4, 'exit')], shown
    start = [f'{ON_ITS_WAY.format(4).replace("the run", "the last run").replace("when you start the same line again", "in 30 seconds")} '
             'Ctrl-C keeps it back.', *s.shows(4, one=True), PRESS_NOW]
    for how, terminal in ('ctrl-c', False), ('docker stop', False), ('ctrl-c', True):
        s.begin(terminal=terminal)
        wait_for(lambda: s.process.poll() is not None or PRESS_NOW in s.says.text())
        time.sleep(2)
        assert s.process.poll() is None and s.end(how) == [*start, *end], s.screen
        assert s.book() == before and len(s.receiver.wire) == mark   # as if nobody had begun
    begun = time.monotonic()
    s.begin()
    s.orders(6)
    waited = time.monotonic() - begun
    s.answered(4, 5, 6)
    assert waited >= 30 and s.end('input') == [*start, NONE_MISSING], (waited, s.screen)
    assert sorted(s.receiver.wire[mark:]) == [(4, 204), (5, 204), (6, 204)], s.receiver.wire[mark:]


@scene
def an_answer_that_comes_too_late(root):
    """The program acts, and its answer needs more than the five seconds: the same order comes three times while the run goes
    on. Each time a line says so, with the number. The notice at the start names the place on the list that has the way out; with
    it, --max-attempts 1 for one address, each order comes once."""
    def lines(what):
        return [line for line in s.screen.splitlines() if line.startswith('pineforge-live: ' + what)]

    again = ('pineforge-live: number 2 got no answer in time (5 seconds) and leaves again in {}: try {} of 3. If your program has '
             f'had it, it trades it once more, unless it leaves out {HAD}.')
    s = Scene(root, 'late')
    s.receiver.plan = {2: ['hold'], 3: ['hold'], 4: ['cut']}
    s.begin()
    s.orders(2)
    told = s.end('input')
    assert s.receiver.wire == [(1, 204), *3 * [(2, 'hold')]], s.receiver.wire
    assert told == [ONE_VAIN.format(2), *s.shows(2, one=True), NOT_THAT, TYPE_THIS, s.command(2)], told
    assert lines('number ') == [again.format('1 second', 2), again.format('2 seconds', 3), GIVEN_UP.format(2, 'no answer in 3 tries')], s.screen
    assert lines('notice: your') + lines('notice: without') == [HAS_TO.format('5 seconds'), ONLY_ONCE.format(3)], s.screen
    s.begin('--max-attempts', '1')
    s.orders(5)
    s.answered(3, 4, 5)
    told = s.end('input')
    assert sorted(s.receiver.wire[4:], key=str) == [(3, 'hold'), (4, 'cut'), (5, 204)], s.receiver.wire
    assert told[-6] == VAIN.format(3, '2, 3 and 4'), told
    assert sorted(lines('number ')) == [GIVEN_UP.format(number, 'no answer in 1 try') for number in (3, 4)], s.screen
    assert lines('notice: your') + lines('notice: without') == [
        HAS_TO.format('5 seconds'), f"{WITHOUT}an order counts as tried in vain and doesn't leave again by itself."], s.screen


@scene
def a_connection_that_was_kept(root):
    """A program that leaves its connections open, as most web servers do, trades an order and then ends the connection without an
    answer. 2.0.2 sends it again in the same moment over another one, and no word says so. Here it comes again only by the run's own
    count, with a line each time; where one try is allowed, once. A last line names each that doesn't leave any more."""
    def one(name, options, delivery, tries):
        s = Scene(root, f'kept-{name}', routes=None if delivery is None else {'delivery': delivery})
        s.receiver.keeps = True
        s.receiver.plan = {3: ['cut'], 5: ['cut'], 6: [500]}
        s.begin(*options)
        for count in range(1, 8):   # one after the other, so that there is an open connection for the next one
            s.orders(count)
            s.answered(count)
        told = s.end('input')
        assert sorted(s.receiver.wire, key=str) == sorted([(1, 204), (2, 204), (4, 204), (6, 500), (7, 204),
                                                           *tries * [(3, 'cut'), (5, 'cut')]], key=str), s.receiver.wire
        lines = [line for line in s.screen.splitlines() if line.startswith('pineforge-live: number ')]
        assert sum(' and leaves again in ' in line for line in lines) == 2 * (tries - 1), lines
        vain = f'no answer in {tries} {"try" if tries == 1 else "tries"}'
        assert sorted(line for line in lines if ' does not leave again ' in line) == [
            GIVEN_UP.format(3, vain), GIVEN_UP.format(5, vain), GIVEN_UP.format(6, 'the answer 500')], lines
        assert len(lines) == 2 * tries + 1 and VAIN.format(3, '3, 5 and 6') in told, lines

    with ThreadPoolExecutor(4) as hands:
        for played in [hands.submit(one, *case) for case in (
                ('one-address', (), None, 3), ('one-try', ('--max-attempts', '1'), None, 1),
                ('routes', (), {'transport_retries': 1, 'retry_backoff_ms': [100]}, 2), ('routes-one-try', (), {}, 1))]:
            played.result()


@scene
def somebody_else_holds_the_ledger(root):
    """For two seconds, and a second try falls due in them: the run waits for the lock and sends. 2.0.2 ends there, exit 1."""
    s = Scene(root, 'held', routes={'delivery': {'transport_retries': 1, 'retry_backoff_ms': [1000]}})
    s.receiver.plan = {3: ['cut', 204]}
    s.begin()
    s.orders(3)
    s.answered(3)
    with closing(sqlite3.connect(s.folder / s.ledger, isolation_level=None)) as other:
        other.execute('BEGIN IMMEDIATE')
        time.sleep(2)
        other.execute('ROLLBACK')
    wait_for(lambda: s.process.poll() is not None or s.receiver.wire[-1] == (3, 204))
    s.orders(4)
    assert s.end('input') == [NONE_MISSING] and s.receiver.wire == [(1, 204), (2, 204), (3, 'cut'), (3, 204), (4, 204)], s.receiver.wire


@scene
def whoever_goes_by_the_notice(root):
    """A routes file, and a program that can't leave out a number. The notice sends its owner to the list and advises no new ledger:
    one knows of no order, and whatever is handed in again would leave again. The list says: the changed file, which this ledger
    refuses, and steps 3 and 5, a new ledger behind a new history that ends where the run has ended. So nothing comes twice."""
    s = Scene(root, 'by-the-notice', routes={'delivery': {'transport_retries': 2, 'retry_backoff_ms': [50, 50]}})
    s.receiver.plan = {2: ['cut']}
    s.begin()
    s.orders(4)
    s.end('input')
    assert s.receiver.wire.count((2, 'cut')) == 3, s.receiver.wire
    told = s.screen.splitlines()
    assert HAS_TO.format('60 seconds') in told and ONLY_ONCE.format(3) in told, s.screen
    assert [line for line in told if 'new ledger' in line] == [NEW_LEDGER.format('orders.sqlite3', 'nothing')], s.screen
    s.begin('--max-attempts', '1')
    s.end('input')
    assert ('pineforge-live: notice: --max-attempts does nothing beside a routes file: its "transport_retries" counts'
            in s.screen.splitlines() and ONLY_ONCE.format(3) in s.screen), s.screen
    file = s.folder / 'routes.json'
    routes = json.loads(file.read_text())
    routes['delivery'].update(transport_retries=0, retry_backoff_ms=[])
    file.write_text(json.dumps(routes))
    s.begin()
    s.end('input', 1)
    assert 'ledger deployment identity or schema mismatch (including webhook routing' in s.screen, s.screen
    mark = len(s.receiver.wire)
    s.anew()
    s.receiver.plan = {1: ['cut']}
    s.begin()
    s.orders(3)
    s.end('input')
    assert s.receiver.wire[mark:] == [(1, 'cut'), (2, 204), (3, 204)], s.receiver.wire[mark:]
    before, behind = s.receiver.traded[:mark], s.receiver.traded[mark:]
    assert len(set(before)) == 4 and len(set(behind)) == 3 and not set(before) & set(behind), s.receiver.traded


@scene
def a_changed_file_under_an_old_ledger(root):
    """The start is refused, and no order leaves. 2.0.2 said "redeploy with a new ledger": whoever did sent every order of the run
    again. Now the screen names the old line, with which the run goes on, and the way to begin anew. The same where a chart is
    asked for that the ledger can't have; whoever has no ledger yet hears nothing of one."""
    s = Scene(root, 'changed', routes={'delivery': {}})
    s.begin()
    s.orders(3)
    s.end('input')
    file = s.folder / 'routes.json'
    before = file.read_text()
    routes = json.loads(before)
    routes['delivery']['total_timeout_ms'] = 5000
    routes['delivery']['connect_timeout_ms'] = 2000
    file.write_text(json.dumps(routes))
    s.begin()
    assert s.end('input', 1) == [A_NEW_ONE, NONE_MISSING], s.screen
    assert OTHER_LINE in s.screen.splitlines(), s.screen
    refused = ("pineforge-live: chart delivery refuses --input-tf 2 with --script-tf 3; omit --input-tf or set it to 3; a ledger made with "
               "--input-tf 1 can't go on")
    s.begin('--input-tf', '2')
    assert s.end('input', 1) == [A_NEW_ONE] and s.screen.splitlines()[0] == refused, s.screen
    right, s.ledger = s.ledger, 'never.sqlite3'
    s.begin('--input-tf', '2')
    assert s.end('input', 1) == [] and s.screen.splitlines() == [refused] and not (s.folder / s.ledger).exists(), s.screen
    s.ledger = right
    assert len(s.receiver.wire) == 3
    file.write_text(before)
    s.begin()
    s.orders(4)
    assert s.end('input') == [NONE_MISSING] and s.receiver.taken == [1, 2, 3, 4], s.screen


@scene
def one_that_never_left(root):
    """Exactly one, and nothing else is missing. Whoever has settled it by hand reads what to do, in `status`, at an end and at a start."""
    s = Scene(root, 'one')
    s.begin()
    s.orders(3)
    s.answered(1, 2, 3)
    s.receiver.every = 'hold'
    s.orders(4)
    wait_for(lambda: s.receiver.wire[-1] == (4, 'hold'))
    s.end('ctrl-c')
    with closing(sqlite3.connect(s.folder / s.ledger)) as book:   # as if the run had ended between the order and its first try
        rule, = book.execute("SELECT sql FROM sqlite_master WHERE name='delivery_log_no_delete'").fetchone()
        book.execute('DROP TRIGGER delivery_log_no_delete')
        book.execute('DELETE FROM delivery_log WHERE event_id=(SELECT event_id FROM events WHERE ordinal=4)')
        book.execute('UPDATE delivery_state SET has_log=0 WHERE ordinal=4')
        book.execute('UPDATE events SET attempts=0 WHERE ordinal=4')
        book.execute(rule)
        book.commit()
    s.receiver.well()
    assert s.status() == [ONE_NEVER.format('when you start the same line again'), SETTLED], s.status()
    s.bars, bars, mark = 99, s.bars, len(s.receiver.wire)
    s.begin()
    assert s.end('input', 1) == [ONE_NEVER.format('as soon as a start gets through'), SETTLED], s.screen
    s.bars = bars
    s.begin()
    assert s.end('input') == [ONE_NEVER.format('now'), SETTLED_NOW, NONE_MISSING], s.screen
    assert s.receiver.wire[mark:] == [(4, 204)], s.receiver.wire[mark:]


@scene
def nobody_waits_for_nothing(root):
    """One was refused and leaves only when it is asked for: a start goes on at once, on a terminal and without one."""
    s = Scene(root, 'no-wait', routes={'delivery': {}})
    s.receiver.plan = {2: [500]}
    s.begin()
    s.orders(4)
    told = s.end('input')
    assert told == ['Target main:', ONE_VAIN.format(2), *s.shows(2, one=True), NOT_THAT, TYPE_THIS, s.command(2)], told
    for count, terminal in (5, False), (6, True):
        begun = time.monotonic()
        s.begin(terminal=terminal)
        s.orders(count)
        s.answered(count)
        waited = time.monotonic() - begun
        assert waited < 25, waited
        assert s.end('input') == ['Target main:', ONE_VAIN.format(2), *s.shows(2, one=True), STOP_IT, STOP_AND_TYPE, s.command(2),
                                  *told], s.screen


@scene
def nothing_is_sent_twice_unasked(root):
    """All taken: without a choice nothing leaves. `--include-delivered` says the number, and sends with `--yes` alone."""
    s = Scene(root, 'choices').begin()
    s.orders(10)
    assert s.end('input') == [NONE_MISSING]
    nothing = {'selected': 0, 'delivered': 0, 'failed': 0, 'pending': 0}
    for choice in ((), ('--undelivered-only',), ('--failed-only',)):
        assert counts(s.ask(*choice)) == nothing and len(s.receiver.wire) == 10
    done = s.ask('--include-delivered', code=2)
    assert done.stdout == '' and len(s.receiver.wire) == 10
    assert words(done.stderr) == ["This would send 10 orders, 10 of them once more after they have been taken: a program "
                                  "that acts on each message trades those twice, at today's price. Nothing was sent. If "
                                  "you want just that, add --yes."], done.stderr
    for wrong in (('--yes',), ('--failed-only', '--undelivered-only'), ('--include-delivered', '--yes', '--failed-only')):
        s.ask(*wrong, code=1)
    assert len(s.receiver.wire) == 10
    assert counts(s.ask('--include-delivered', '--yes')) == {'selected': 10, 'delivered': 10, 'failed': 0, 'pending': 0}
    assert sorted(s.receiver.taken) == sorted(2 * list(range(1, 11)))
    # A receiver that knows the numbers refuses them the second time. They have been taken all the same.
    s.receiver.every = 409
    assert counts(s.ask('--include-delivered', '--yes', code=2))['failed'] == 10
    s.receiver.well()
    mark = len(s.receiver.wire)
    assert counts(s.ask()) == nothing and counts(s.ask('--undelivered-only', '--from', '4')) == nothing
    s.begin()
    assert s.end('input') == [NONE_MISSING] and len(s.receiver.wire) == mark
    assert counts(s.ask('--failed-only'))['selected'] == 10   # what failed at its last attempt, as before


@scene
def one_after_the_other(root):
    """Never tried and tried in vain between each other: they arrive by their numbers, ten times of ten, and none behind one that is refused."""
    s = Scene(root, 'in-order', routes={'delivery': {}}).begin()
    s.orders(10)
    s.answered(*range(1, 11))
    s.receiver.every = 'hold'
    s.orders(14)
    wait_for(lambda: len(s.receiver.wire) == 11)
    s.end('ctrl-c')
    s.receiver.well()
    s.receiver.every = 500
    done = s.ask('--from', '13', code=2)
    assert counts(done) == {'selected': 2, 'delivered': 0, 'failed': 1, 'pending': 1}
    assert words(done.stderr) == ['Number 13 was not taken (answer 500): nothing behind it was sent. If your program has '
                                  'it already, go on with --from 14.'], done.stderr
    state = s.query("SELECT ordinal,unsent,has_log FROM delivery_state WHERE pending=1 ORDER BY ordinal")
    assert state == [(11, 1, 1), (12, 1, 0), (13, 0, 1), (14, 1, 0)], state
    s.receiver.well()

    def copy(name):
        folder = s.folder / name
        folder.mkdir()
        for part in s.folder.glob(s.ledger + '*'):
            shutil.copy2(part, folder / part.name)
        return folder

    for k in range(10):
        mark = len(s.receiver.taken)
        assert counts(s.ask(folder=copy(f'again-{k}')))['delivered'] == 4
        assert s.receiver.since(mark) == [11, 12, 13, 14], (k, s.receiver.since(mark))
    s.receiver.plan, folder, mark = {13: [409]}, copy('refused'), len(s.receiver.taken)
    done = s.ask(folder=folder, code=2)
    assert counts(done) == {'selected': 4, 'delivered': 2, 'failed': 1, 'pending': 1}
    assert words(done.stderr) == ['Number 13 was not taken (answer 409): nothing behind it was sent. If your program has '
                                  'it already, go on with --from 14.'], done.stderr
    assert s.receiver.since(mark) == [11, 12]
    assert counts(s.ask('--from', '14', folder=folder))['delivered'] == 1 and s.receiver.since(mark) == [11, 12, 14]


@scene
def a_second_try_comes_ahead_of_the_next_order(root):
    s = Scene(root, 'second-try', routes={'delivery': {'transport_retries': 2, 'retry_backoff_ms': [150, 150]}})
    s.receiver.every = 500
    s.begin()
    s.orders(5)
    told = s.end('input')
    assert told == ['Target main:', VAIN.format(5, '1, 2, 3, 4 and 5'), *s.shows(1), NOT_THAT, TYPE_THIS, s.command(1)], told
    s.receiver.well()
    s.receiver.plan, mark = {2: ['cut', 204]}, len(s.receiver.wire)
    assert counts(s.type(told[-1]))['delivered'] == 5
    assert s.receiver.wire[mark:] == [(1, 204), (2, 'cut'), (2, 204), (3, 204), (4, 204), (5, 204)], s.receiver.wire[mark:]


@scene
def an_old_one_does_not_ride_along(root):
    """Number 3 was refused two days ago, as before a weekend. It is named with its day, and the line for the newer ones
    leaves it out. Whose program still waits for it has a line for it, too."""
    s = Scene(root, 'old', routes={'delivery': {}})
    s.receiver.plan = {3: [422]}
    s.begin()
    s.orders(6)
    s.answered(*range(1, 7))
    assert s.end('ctrl-c')[1] == ONE_VAIN.format(3)
    day = s.days_ago(2)
    s.receiver.well()
    s.begin()
    s.orders(8)
    s.answered(7, 8)
    s.receiver.every = 'hold'
    s.orders(9)
    wait_for(lambda: s.receiver.wire[-1] == (9, 'hold'))
    told = s.end('ctrl-c')
    alone_at_the_start = ['Target main:', OLD_ALONE.format(3, day), f"{OLD_SETTLED}: {STOP_TYPE_START}; it goes at today's price:",
                          s.command(3), f'If neither is so, stop this run (Ctrl-C), {ANEW}']
    alone = ['Target main:', OLD_ALONE.format(3, day), f"{OLD_SETTLED}, type this before you start again; it goes at today's price:",
             s.command(3), f'If neither is so, {ANEW}']
    assert told[:5] == alone_at_the_start, told
    # Beside one that was on its way: the line for the old one would send that one, too. So the other half stands above it.
    beside = [OLD_ALONE.format(3, day), *s.shows(3)]
    for_it = "if it still waits for the older one, type this before you start again; it goes at today's price:"
    assert told[5:] == ['Target main:', ON_ITS_WAY.format(9), *beside, NOT_THAT, f'{JUST_START} But {for_it}', s.command(3)], told
    s.receiver.plan = {9: [500]}
    s.begin()
    s.orders(10)
    wait_for(lambda: s.receiver.wire[-1] == (10, 'hold'))
    told = s.end('ctrl-c')
    assert told[2:7] == [*beside, PRESS_NOW, f'{REST}and it still waits for the older one, {STOP_TYPE_START}; it goes at today\'s price:'], told
    assert told[8:] == ['Target main:', ON_ITS_WAY.format(10), ONE_VAIN.format(9), OLD_TOO.format(3, day), *s.shows(3), NOT_THAT,
                        TYPE_THIS, s.command(9), WITHOUT_THE_OLD_ONE.format(3)], told
    s.receiver.well()
    mark = len(s.receiver.taken)
    assert counts(s.type(told[-2]))['selected'] == 2 and s.receiver.since(mark) == [9, 10]
    s.begin()
    assert s.end('input') == [*alone_at_the_start, *alone] and s.status() == alone and 3 not in s.receiver.taken
    assert counts(s.type(alone[3]))['selected'] == 1 and s.receiver.taken[-1] == 3 and s.status() == [NONE_MISSING]


@scene
def status_says_it_before_the_start(root):
    """Whoever asks before the start reads the same numbers as at the start, and nothing has left. An answer always comes."""
    s = Scene(root, 'status', routes={'delivery': {}})
    s.begin()
    s.orders(1)
    assert s.end('input') == [NONE_MISSING] == s.status()
    s.receiver.plan = {3: [422]}
    s.begin()
    s.orders(4)
    s.end('input')
    day = s.days_ago(2)
    s.receiver.plan, s.receiver.every = {5: [500]}, 'hold'
    s.begin()
    s.orders(8)
    wait_for(lambda: s.receiver.wire[-1] == (6, 'hold'))
    end = s.end('ctrl-c')[5:]   # behind what the start says of number 3
    mark = len(s.receiver.wire)
    assert s.status() == end == ['Target main:', NEVER.format(2), ON_ITS_WAY.format(6), ONE_VAIN.format(5), OLD_TOO.format(3, day),
                                 *s.shows(3), NOT_THAT, TYPE_THIS, s.command(5), WITHOUT_THE_OLD_ONE.format(3)], end
    assert len(s.receiver.wire) == mark
    s.receiver.well()
    s.begin()
    s.answered(6, 7, 8)
    start = s.end('input')[:len(end)]
    numbers = [[re.findall(r'\d+', re.sub(rf', the oldest with {PRICE}| in 30 seconds', '', line)) for line in some] for some in (end, start)]
    assert numbers[0] == numbers[1] and start[-2] == end[-2], start
    assert sorted(number for number, _ in s.receiver.wire[mark:]) == [6, 7, 8]


@scene
def the_end_of_the_input(root):
    """A run that ends as it should, exit 0, with one order tried three times and one refused."""
    s = Scene(root, 'end', routes={'delivery': {'transport_retries': 2, 'retry_backoff_ms': [50, 50]}})
    s.receiver.plan = {2: ['cut'], 4: [422]}
    s.begin()
    s.orders(5)
    told = s.end('input')
    assert [row for row in s.receiver.wire if row[0] == 2] == 3 * [(2, 'cut')]
    assert told == ['Target main:', VAIN.format(2, '2 and 4'), *s.shows(2), NOT_THAT, TYPE_THIS, s.command(2)], told
    # An answer, 422 here, is final. Only what got none leaves again.
    said = [line.split(' If ')[0] for line in s.screen.splitlines() if line.startswith('pineforge-live: number ')]
    assert sorted(said) == sorted([
        *(f'pineforge-live: number 2 got no answer (the connection failed or ended) and leaves again in 0.05 seconds: try {k} of 3.'
          for k in (2, 3)), GIVEN_UP.format(2, 'no answer in 3 tries'), GIVEN_UP.format(4, 'the answer 422')]), said


@scene
def a_yes_without_the_rest_is_a_yes(root):
    """The receiver says 200 and then nothing more. The log counts that as failed, but the order has been taken."""
    s = Scene(root, 'half', routes={'delivery': {'connect_timeout_ms': 3000, 'total_timeout_ms': 3000}})
    s.receiver.plan = {2: ['half'], 3: [500], 4: [500]}
    s.begin()
    s.orders(4)
    told = s.end('input')
    assert s.query("SELECT success,http_status FROM delivery_log JOIN events USING(event_id) "
                   "WHERE phase='completed' AND ordinal=2") == [(0, 200)]
    assert told[1:2] == [VAIN.format(2, '3 and 4')], told
    s.receiver.well()
    s.receiver.plan = {3: ['half']}
    assert counts(s.type(told[-1])) == {'selected': 2, 'delivered': 2, 'failed': 0, 'pending': 0}
    assert counts(s.ask())['selected'] == 0 and s.receiver.taken == [1, 2, 3, 4], s.receiver.taken


@scene
def numbers_that_the_receiver_knows(root):
    """With --order-events an order has another place in the ledger than its number. The words name the number, `--from` the place."""
    s = Scene(root, 'order-events', routes={'delivery': {}})
    s.receiver.plan = {3: [500], 4: [500], 6: [500]}
    s.begin('--order-events')
    s.orders(6)
    told = s.end('input')
    place = {json.loads(payload)['sequence']: ordinal for ordinal, payload in s.query('SELECT ordinal,payload FROM events')
             if '"event":"order_action"' in payload}
    assert len(place) == 6 and all(place[number] > number for number in (3, 4, 6)), place
    assert told == ['Target main:', VAIN.format(3, '3, 4 and 6'), *s.shows(place[3]), NOT_THAT, TYPE_THIS, s.command(place[3])], told
    shown = [json.loads(line) for line in s.type(told[3]).stdout.splitlines()]
    assert [row['sequence'] for row in shown if row['event'] == 'order_action'] == [3, 4, 5, 6], shown
    s.receiver.well()
    s.receiver.plan, mark = {4: [409]}, len(s.receiver.wire)
    done = s.type(told[-1], code=2)
    assert words(done.stderr) == ['Number 4 was not taken (answer 409): nothing behind it was sent. If your program has '
                                  f'it already, go on with --from {place[4] + 1}.'], done.stderr
    assert counts(s.ask('--from', str(place[4] + 1)))['delivered'] == 1
    assert s.receiver.wire[mark:] == [(3, 204), (4, 409), (6, 204)], s.receiver.wire[mark:]


@scene
def many_numbers(root):
    s = Scene(root, 'many', routes={'delivery': {'max_in_flight': 8}})
    s.receiver.plan = {number: [500] for number in range(3, 11)}
    s.begin()
    s.orders(11)
    told = s.end('input')
    assert told[1] == VAIN.format(8, '3, 4, 5, 6, 7 and 3 more') and told[-1] == s.command(3), told


@scene
def the_ledger_is_full(root):
    """Exit 3: the same line would stop once more, so the words name the option."""
    s = Scene(root, 'full', routes={'delivery': {'connect_timeout_ms': 3000, 'total_timeout_ms': 3000}})
    s.receiver.plan = {3: [500]}
    s.begin()
    s.orders(4)
    s.answered(1, 2, 3, 4)
    size = sum((s.folder / (s.ledger + part)).stat().st_size for part in ('', '-wal', '-shm'))
    s.end('ctrl-c')
    s.receiver.every = 'hold'
    s.begin('--max-ledger-bytes', str(size + 1_500_000))
    s.orders(6)
    wait_for(lambda: s.receiver.wire[-1][0] == 5)
    try:
        while s.process.poll() is None:
            s.process.stdin.write(s.row() + '\n')
            s.process.stdin.flush()
    except BrokenPipeError:
        pass
    told = s.end('itself', 3)[7:]   # behind what the start says
    assert json.loads(s.summary)['inputs_committed'] > 12
    assert told[0] == 'Target main:' and re.fullmatch(
        r'\d+ orders never left: they leave by themselves when you start again with a larger --max-ledger-bytes, at one moment, '
        r'and can arrive in another order\.', told[1]), told
    assert told[-6:] == [told[-6], *s.shows(3), NOT_THAT, TYPE_THIS, s.command(3)] and 'tried in vain' in told[-6], told
    waiting = s.query('SELECT COUNT(*) FROM delivery_state WHERE unsent=1')[0][0]
    s.receiver.well()
    s.bars = s.query('SELECT COUNT(*) FROM inputs')[0][0]
    mark = len(s.receiver.taken)
    s.begin()
    s.end('input')
    assert waiting > 1 and len(s.receiver.since(mark)) == waiting and 3 not in s.receiver.since(mark)


@scene
def each_address_for_itself(root):
    """Entries go to one address, exits to another one. Each has its words, and the line sends to the one that it names."""
    s = Scene(root, 'two')
    other = Receiver()
    (s.folder / 'routes.json').write_text(json.dumps({
        'schema_version': 1, 'default_target': 'entries', 'rules': [{'match': {'kind': 'exit'}, 'target': 'exits'}],
        'targets': {'entries': {'url': s.receiver.url, 'secret_env': 'UNDELIVERED_HMAC'},
                    'exits': {'url': other.url, 'secret_env': 'UNDELIVERED_HMAC'}}}))
    s.options = ['--webhook-routes', 'routes.json']
    s.receiver.plan, other.every = {3: [500]}, 500
    s.begin()
    s.orders(6)
    told = s.end('input')
    entries = ['Target entries:', ONE_VAIN.format(3), *s.shows(3, one=True), NOT_THAT, TYPE_THIS, s.command(3, 'entries')]
    exits = ['Target exits:', VAIN.format(3, '2, 4 and 6'), *s.shows(2), NOT_THAT, TYPE_THIS, s.command(2, 'exits')]
    assert told == [*entries, *exits], told
    s.receiver.well()
    other.well()
    s.type(exits[-1])
    assert other.taken == [2, 4, 6] and sorted(s.receiver.taken) == [1, 5]
    s.type(entries[-1])
    assert other.taken == [2, 4, 6] and s.receiver.taken[-1] == 3


@scene
def orders_to_nobody_are_not_counted(root):
    s = Scene(root, 'nobody', routes={'rules': [{'match': {'kind': 'entry'}, 'target': None}]}).begin()
    s.orders(6)
    assert s.end('input') == [NONE_MISSING] and s.receiver.taken == [2, 4, 6]
    s.begin()
    s.orders(7)
    assert s.end('ctrl-c') == [NONE_MISSING] == s.status() and counts(s.ask())['selected'] == 0
    s = Scene(root, 'no-address')
    s.options = []
    s.begin()
    s.orders(4)
    assert s.end('error', 1) == [] and s.status() == ['This run has no address: its orders go to nobody.']


@scene
def beside_a_running_program(root):
    """A request to it: the refused one alone, once. One that was taken and refused later is never sent there."""
    s = Scene(root, 'control', routes={'delivery': {'max_in_flight': 8}})
    s.receiver.plan = {3: [500]}
    s.begin('--control-dir', 'control')
    s.orders(6)
    s.answered(*range(1, 7))
    s.receiver.well()
    assert s.status() == [GOING_ON]   # an order that has failed could still wait for its next try
    mark = len(s.receiver.wire)
    for choice, due in (((), [3]), (('--undelivered-only',), []), (('--failed-only',), [])):
        request = counts(s.ask(*choice, '--control-dir', 'control'))
        assert request['queued'] is True
        answer = s.folder / 'control' / (request['request_id'] + '.ack.json')
        wait_for(answer.exists)
        assert json.loads(answer.read_text())['selected'] == len(due)
        wait_for(lambda: s.query("SELECT COUNT(*) FROM delivery_log WHERE request_id<>'' AND phase='completed'") == [(1,)])
        assert s.receiver.wire[mark:] == [(3, 204)], s.receiver.wire
    s.ask('--include-delivered', '--control-dir', 'control', code=2)
    assert 'the runner is running: stop it first' in s.ask(code=1).stderr
    s.end('ctrl-c')
    s.receiver.plan = {4: [409]}
    assert counts(s.ask('--include-delivered', '--yes', '--from', '3', code=2))['failed'] == 1
    s.receiver.well()
    s.begin('--control-dir', 'control')
    s.orders(7)
    s.answered(7)
    mark = len(s.receiver.wire)
    refusal = s.ask('--control-dir', 'control', code=1).stderr
    assert 'number 4 has been taken, but its last attempt failed' in refusal, refusal
    assert 'Stop the run and type the same line without --control-dir' in refusal, refusal
    assert counts(s.ask('--from', '5', '--control-dir', 'control'))['queued'] is True
    assert s.end('input') == [NONE_MISSING] and len(s.receiver.wire) == mark
    assert counts(s.ask())['selected'] == 0 and len(s.receiver.wire) == mark


@scene
def a_request_that_a_stop_cuts_off(root):
    """It goes on at the next start and sends each order that it names, begun or not. So the command leaves these out,
    and each arrives once, however the run has ended."""
    of_one = ('1 order was tried in vain and leaves once more {}, because `redeliver --control-dir` has asked for it and that is still '
              'open: number 3.' + NO_YES,
              ' Ctrl-C keeps it back.',
              'Number 3 was left out: `redeliver --control-dir` has asked for it and that is still open, so it leaves by itself when the run '
              'goes on.')
    of_three = ('3 orders were tried in vain and leave once more {}, because `redeliver --control-dir` has asked for them and that is still open: numbers 3, '
                '4 and 5.' + NO_YES_FOR_THEM, ' Ctrl-C keeps them back.',
                'Numbers 3, 4 and 5 were left out: `redeliver --control-dir` has asked for them and that is still open, so they leave by themselves '
                'when the run goes on.')

    def one(how, code, vain, told, kept, left_out):
        s = Scene(root, f'request-{how}-{len(vain)}', routes={'delivery': {}})
        s.receiver.plan = {number: [500] for number in vain}
        s.begin('--control-dir', 'control')
        s.orders(6)
        s.answered(*range(1, 7))
        s.receiver.every, s.receiver.plan = 'hold', {}
        assert counts(s.ask('--control-dir', 'control'))['queued'] is True
        wait_for(lambda: s.receiver.wire[-1] == (3, 'hold'))   # one at a time: 4 and 5 wait for their turn
        again = s.ask('--control-dir', 'control', code=1).stderr
        assert 'a request for number 3 is still open' in again, again
        end, asked, mark = s.end(how, code), s.status(), len(s.receiver.wire)
        shows = s.shows(3, one=len(vain) == 1)
        assert asked == ['Target main:', told.format('when you start the same line again'), *shows, NOT_AGAIN, JUST_START], asked
        assert end == ([] if how == 'kill' else asked), end
        s.receiver.well()
        done = s.ask('--from', '3')
        assert counts(done) == {'selected': 0, 'delivered': 0, 'failed': 0, 'pending': 0}, done.stdout
        assert words(done.stderr) == [left_out] and len(s.receiver.wire) == mark, done.stderr
        s.begin('--control-dir', 'control')
        wait_for(lambda: len(s.receiver.wire) == mark + len(vain))
        s.orders(7)
        s.answered(7)
        start = s.end('input')
        assert start == ['Target main:', told.format('in 30 seconds') + kept, *shows, PRESS_NOW, NONE_MISSING], start
        assert sorted(s.receiver.wire[mark:]) == [(number, 204) for number in (*vain, 7)], s.receiver.wire[mark:]

    with ThreadPoolExecutor(4) as hands:   # side by side, for each waits its thirty seconds
        for played in [hands.submit(one, how, code, vain, *texts) for how, code in (('ctrl-c', 0), ('kill', -signal.SIGKILL))
                       for vain, texts in (((3,), of_one), ((3, 4, 5), of_three))]:
            played.result()


@scene
def an_order_would_come_more_than_once(root):
    """An open request sends what has been taken as well, and what leaves by itself. That is the first thing to read."""
    s = Scene(root, 'more-than-once', routes={'delivery': {}})

    def told(orders, it, numbers, first, start=False):
        when, kept = ('in 30 seconds', f' Ctrl-C keeps {it} back.') if start else ('when you start the same line again', '')
        return ['Target main:', f'{orders} your program MORE THAN ONCE {when}, because `redeliver --control-dir` has asked for {it} and that is still open: '
                f'{numbers}.{kept}', *s.shows(first, one=it == 'it'), *([PRESS_NOW, NONE_MISSING] if start else [NOT_AGAIN, JUST_START])]

    s.begin('--control-dir', 'control')
    s.orders(7)
    s.answered(*range(1, 8))
    s.receiver.every = 'hold'
    s.orders(8)
    wait_for(lambda: s.receiver.wire[-1] == (8, 'hold'))
    assert counts(s.ask('--include-delivered', '--yes', '--from', '6', '--control-dir', 'control'))['queued'] is True
    wait_for(lambda: s.query('SELECT COUNT(*) FROM redelivery_requests') == [(1,)])
    end, mark = s.end('ctrl-c'), len(s.receiver.wire)
    assert end == s.status() == told('3 orders reach', 'them', 'numbers 6, 7 and 8', 6), end
    s.receiver.well()
    done = s.ask()
    assert counts(done)['selected'] == 0 and words(done.stderr)[0].startswith('Numbers 6, 7 and 8 were left out: '), done
    assert len(s.receiver.wire) == mark
    start = s.begin().end('input')
    assert start == told('3 orders reach', 'them', 'numbers 6, 7 and 8', 6, start=True), start
    assert sorted(s.receiver.wire[mark:]) == [(6, 204), (7, 204), (8, 204), (8, 204)], s.receiver.wire[mark:]

    s.receiver.plan = {9: [500]}   # and one in vain that is asked for twice, with the choice that looks at nothing
    s.begin('--control-dir', 'control')
    s.orders(9)
    s.answered(9)
    s.receiver.every, s.receiver.plan = 'hold', {}
    for requests in 2, 3:
        s.ask('--failed-only', '--control-dir', 'control')
        wait_for(lambda: s.query('SELECT COUNT(*) FROM redelivery_requests') == [(requests,)])
    wait_for(lambda: s.receiver.wire[-1] == (9, 'hold'))
    end, mark = s.end('ctrl-c'), len(s.receiver.wire)
    assert end == s.status() == told('1 order reaches', 'it', 'number 9', 9), end
    s.receiver.well()
    s.begin().end('input')
    assert s.receiver.wire[mark:] == [(9, 204), (9, 204)], s.receiver.wire[mark:]
    assert s.begin().end('input') == [NONE_MISSING] == s.status() and len(s.receiver.wire) == mark + 2


@scene
def requests_that_are_through_cost_nothing(root):
    """A loop that asks once a minute leaves a row each time, 43,200 in a month, nearly all of them with nothing to send.
    And an order that is refused for good is found each time: 10,000 requests in a week that have sent it and are through.
    2.0.2 held all of them against all orders, again and again: an order came seconds late."""
    s = Scene(root, 'loop', routes={'delivery': {'max_in_flight': 8}})
    s.receiver.plan = {7: [500, 204]}
    s.begin('--control-dir', 'control')
    s.orders(300)
    s.answered(*range(1, 301))
    for asked in 1, 2:   # the first request finds number 7, the second one nothing
        s.ask('--failed-only', '--control-dir', 'control')
        wait_for(lambda: s.query('SELECT selected FROM redelivery_requests ORDER BY request_order') == [(1,), (0,)][:asked])
        wait_for(lambda: s.receiver.wire[-1] == (7, 204))
    s.end('input')
    with closing(sqlite3.connect(s.folder / s.ledger)) as book:
        for table, columns, which, more in (
                ('delivery_log', 'event_id,target_id,delivery_id,attempt,phase,started_at,ended_at,http_status,error_category,success',
                 "request_id<>''", 9_999),
                *(('redelivery_requests', 'target_id,from_ordinal,through_ordinal,failed_only,snapshot_log,selected,accepted_at',
                   f'selected={found}', more) for found, more in ((1, 9_999), (0, 43_199)))):
            book.execute(f'WITH RECURSIVE n(k) AS (SELECT 1 UNION ALL SELECT k+1 FROM n WHERE k<{more}) INSERT INTO {table}'
                         f'(request_id,{columns}) SELECT request_id||k,{columns.replace("attempt", "attempt+k")} FROM {table},n WHERE {which}')
        book.commit()
    assert s.query('SELECT COUNT(*),SUM(selected) FROM redelivery_requests') == [(53_200, 10_000)]

    def quickest(what):
        """The best of five, in seconds: a busy machine can hold up some of them, but none for five seconds."""
        found = []
        for k in range(5):
            begun = time.monotonic()
            what(k)
            found.append(time.monotonic() - begun)
            if found[-1] > 5:
                break
        return min(found)

    def one_order(k):
        s.orders(301 + k)
        wait_for(lambda: s.receiver.wire[-1] == (301 + k, 204))

    s.begin()
    order = quickest(one_order)   # 0.03 on a machine with nothing else to do; 2.0.2 takes 27 there
    assert order < 2, f'an order was at the receiver behind {order:.3f} s'
    assert s.end('input') == [NONE_MISSING] == s.status()
    asked = quickest(lambda k: s.status())   # the question that a start and an end ask, too
    assert asked < 2, f'status took {asked:.3f} s'


@scene
def a_start_that_does_not_get_through(root):
    s = Scene(root, 'no-start')
    s.receiver.plan, s.receiver.every = {1: [500]}, 'hold'
    s.begin()
    s.orders(2)
    wait_for(lambda: len(s.receiver.wire) == 2)
    s.answered(1)
    s.end('ctrl-c')
    s.receiver.well()
    s.bars = 99
    s.begin()
    told = s.end('input', 1)
    assert 'from-input skips unrecorded inputs' in s.screen
    assert told == ['Number 2 was on its way when the run stopped: it may have arrived, and it leaves once more as soon '
                    'as a start gets through.', ONE_VAIN.format(1), *s.shows(1), NOT_THAT, TYPE_THIS, s.command(1)], told
    assert s.receiver.taken == []


def as_of_the_first_layout(s, taken):
    """This ledger as the first versions wrote it, with so many orders taken."""
    with closing(sqlite3.connect(s.folder / s.ledger)) as book:
        for name, in book.execute("SELECT name FROM sqlite_master WHERE type='trigger'").fetchall():
            book.execute(f'DROP TRIGGER {name}')
        for name in ('delivery_state', 'delivery_targets', 'delivery_totals', 'delivery_log', 'event_routes',
                     'routing_configuration', 'redelivery_requests', 'report_checkpoints', 'report_integrity',
                     'report_snapshots'):
            book.execute(f'DROP TABLE {name}')
        book.execute('ALTER TABLE events DROP COLUMN created_at_ms')
        book.execute('UPDATE events SET acknowledged=ordinal<=?,attempts=ordinal<=?', (taken, taken))
        book.commit()


@scene
def a_ledger_of_the_first_layout(root):
    """It has no log and no routes. Two of its four orders have been taken, or three: only their mark says so."""
    for taken in 2, 3:
        s = Scene(root, f'first-layout-{taken}').begin()
        s.orders(4)
        s.end('input')
        words_now = ([ONE_NEVER.format('now'), SETTLED_NOW] if taken == 3 else
                     ['2 orders never left: they leave by themselves now, at one moment, and can arrive in another order.',
                      *s.shows(3), OUT_ALREADY])
        as_of_the_first_layout(s, taken)
        assert s.ask(code=1).stderr == f'pineforge-live: {OLDEST}\n'
        # `status` never counted such a ledger with an SQLite before 3.39, as a release has it: exit 1. Else it says that it can't say.
        done = subprocess.run([runner, 'status', '--ledger', s.ledger], cwd=s.folder, capture_output=True, text=True)
        assert (done.returncode, done.stdout, done.stderr) == (1, '', 'pineforge-live: native ledger database operation failed\n') or \
            done.stderr == f"pineforge-live: which orders haven't arrived can't be said: {OLDEST}\n", done
        mark = len(s.receiver.taken)
        begun = time.monotonic()
        s.begin()
        told = s.end('input')
        assert told == [*words_now, NONE_MISSING] and time.monotonic() - begun < 25, told   # never been there: no start waits for them
        assert sorted(s.receiver.since(mark)) == list(range(taken + 1, 5)), s.receiver.since(mark)
        assert counts(s.ask())['selected'] == 0 and len(s.receiver.taken) == 8 - taken


@scene
def the_program_says_which_one_it_is(root):
    done = subprocess.run([runner, '--version'], capture_output=True, text=True)
    assert done.returncode == 0 and re.fullmatch(r'pineforge-live \d+\.\d+\.\d+\S*\n', done.stdout), done
    text = subprocess.run([runner, '--help'], capture_output=True, text=True).stdout
    assert all(word in text for word in ('--undelivered-only', '--failed-only', '--include-delivered --yes'))


def the_running_bar():
    """When the bar opened that runs now. It has twenty seconds to go at least."""
    while BAR - now() % BAR < 20_000:
        time.sleep(1)
    return now() // BAR * BAR


def a_line_like(pattern, screen):
    found = [line for line in screen.splitlines() if re.fullmatch(pattern, line)]
    assert len(found) == 1, (pattern, screen)
    return found[0]


@scene
def a_mistyped_ledger(root):
    """The run has sent four orders. The same line with another ledger's name: that one is new, the feed hands in the same prices, and
    all four would leave again. The screen names them, and Ctrl-C keeps them back. The same slip once more is no different. The
    right ledger goes on."""
    s = Scene(root, 'mistyped', begins=hours_ago(3))
    s.begin(pause=0)
    s.orders(4)
    s.answered(1, 2, 3, 4)
    assert s.end('input') == [NONE_MISSING] and NEW_LEDGER.format('orders.sqlite3', 'nothing') in s.screen.splitlines(), s.screen
    s.another_ledger('life.sqlite3')
    s.begin()
    s.orders(4)
    s.sees(THEM[-1])
    assert s.end('ctrl-c') == [NEVER.format(4), *s.shows(1), NOT_AGAIN, JUST_START, ANOTHER] == s.status(), s.screen
    a_line_like(rf"pineforge-live: notice: 4 orders come from before this start, the oldest with {PRICE}\. They leave in 30 seconds, "
                r"at today's price, and no new order leaves ahead of them\.", s.screen)
    assert set(THEM) <= set(s.screen.splitlines()) and NEW_LEDGER.format('life.sqlite3', 'nothing') in s.screen, s.screen
    s.begin(terminal=True)
    s.sees(LATE_PRESS_NOW)
    told = s.end('ctrl-c')
    assert re.fullmatch(rf"4 orders never left, the oldest with {PRICE}: they leave by themselves in 30 seconds, at today's price, at one "
                        r'moment, and can arrive in another order\. Ctrl-C keeps them back\.', told[0]), told
    assert told[1:] == [*s.shows(1), LATE_PRESS_NOW, NEVER.format(4), *s.shows(1), NOT_AGAIN, JUST_START, ANOTHER], told
    assert 'is a new ledger' not in s.screen and sorted(s.receiver.wire) == [(n, 204) for n in (1, 2, 3, 4)]
    s.ledger, s.bars = 'orders.sqlite3', 8
    s.begin(pause=2)
    s.orders(5)
    s.answered(5)
    assert s.end('input') == [NONE_MISSING] and named(s.screen) == [(1, 2)] and s.receiver.wire[4:] == [(5, 204)], s.screen
    a_line_like(rf"pineforge-live: notice: 1 order comes from before this start, with {PRICE}\. It leaves in 2 seconds, at today's price, "
                r'and no new order leaves ahead of it\.', s.screen)
    assert set(IT) <= set(s.screen.splitlines()), s.screen


@scene
def nobody_stops_it(root):
    """Behind `| tee` and in a file no terminal is there, and behind the first one somebody sits all the same. The words stand there,
    thirty seconds are given, and then all of them leave in their order."""
    def play(name, behind):
        s = Scene(root, name, routes={'delivery': {}}, begins=hours_ago(5))
        (s.folder / 'feed.jsonl').write_text(''.join(s.row() + '\n' for _ in range(8)))
        s.bars, begun = 0, time.monotonic()
        done = subprocess.run(['sh', '-c', shlex.join(s.line(feed='feed.jsonl')) + behind], cwd=s.folder, env=environment,
                              capture_output=True, text=True)
        log = (s.folder / 'run.log').read_text()
        assert done.returncode == 0 and named(log) == [(4, 30)] and set(THEM) <= set(log.splitlines()), (done, log)
        assert s.receiver.wire == [(n, 204) for n in (1, 2, 3, 4)] and s.receiver.times[0] - begun >= 30, (s.receiver.times, begun)
        assert log.index(THEM[-1]) < log.index(NONE_MISSING), log
    with ThreadPoolExecutor(2) as both:
        list(both.map(lambda how: play(*how), (('tee', ' 2>&1 | tee -i run.log'), ('file', ' > run.log 2>&1'))))


@scene
def an_old_copy_of_the_ledger(root):
    """Last night's ledger, brought back, or the same line in the folder of a copy: it has sent orders, but not those behind it."""
    s = Scene(root, 'copy', begins=hours_ago(4))
    s.begin(pause=0)
    s.orders(2)
    s.answered(1, 2)
    s.end('input')
    shutil.copy(s.folder / s.ledger, s.folder / 'copy.sqlite3')
    s.begin(pause=0)
    s.orders(4)
    s.answered(3, 4)
    s.end('input')
    s.ledger, s.bars = 'copy.sqlite3', 4
    s.begin()
    s.orders(4)
    s.sees(THEM[-1])
    assert s.end('ctrl-c') == [NEVER.format(2), *s.shows(3), NOT_AGAIN, JUST_START] and named(s.screen) == [(2, 30)], s.screen
    assert sorted(s.receiver.wire) == [(n, 204) for n in (1, 2, 3, 4)], s.receiver.wire


@scene
def a_feed_that_takes_long(root):
    """The old prices come in two halves. Each half is named by itself and leaves behind its own seconds, and one out of the bar that
    still runs waits behind them, for they are in front of it. All in their order."""
    s = Scene(root, 'slow-feed', routes={'delivery': {}}, begins=the_running_bar() - 10 * BAR)
    s.begin(pause=4)
    s.orders(2)
    s.sees(THEM[-1])
    s.orders(4)
    wait_for(lambda: s.process.poll() is not None or len(named(s.says.text())) == 2)
    s.orders(5)
    s.answered(5)
    assert s.end('input') == [NONE_MISSING] and named(s.screen) == [(2, 4), (2, 4)] and '2 more orders come from' in s.screen, s.screen
    told = s.screen.splitlines()
    assert [told.count(line) for line in (THEM[0], LATER_ONES, THEM[1])] == [1, 1, 2], s.screen
    assert s.receiver.wire == [(n, 204) for n in (1, 2, 3, 4, 5)], s.receiver.wire
    first, second = s.says.when('notice: 2 orders come'), s.says.when('notice: 2 more orders come')
    assert s.receiver.times[0] - first >= 3.9 and s.receiver.times[2] - second >= 3.9, (first, second, s.receiver.times)


@scene
def a_missed_exit_and_a_new_entry(root):
    """The run stood while its exit was due. The exit is named and waits, and the entry of the bar that still runs doesn't pass it."""
    s = Scene(root, 'exit', routes={'delivery': {}}, begins=the_running_bar() - 6 * BAR)
    s.begin(pause=0)
    s.orders(1)
    s.answered(1)
    s.end('input')
    s.begin(pause=2)
    s.orders(3)
    s.answered(3)
    assert s.end('input') == [NONE_MISSING] and named(s.screen) == [(1, 2)] and set(IT) <= set(s.screen.splitlines()), s.screen
    assert s.receiver.wire == [(1, 204), (2, 204), (3, 204)] and [leg for _, leg in s.receiver.traded] == ['entry', 'exit', 'entry']
    assert s.receiver.times[1] - s.says.when(IT[-1]) >= 1.9


@scene
def two_addresses_and_one_sequence(root):
    """Entries go to one address and exits to another. The entry is old and waits; its exit comes with a new price, and must not be
    there half a minute ahead of it: whoever keeps one account behind both would hold the position for good."""
    s = Scene(root, 'one-sequence', begins=the_running_bar() - 8 * BAR)
    other = Receiver()
    (s.folder / 'routes.json').write_text(json.dumps({
        'schema_version': 1, 'default_target': 'entries', 'rules': [{'match': {'kind': 'exit'}, 'target': 'exits'}],
        'targets': {'entries': {'url': s.receiver.url, 'secret_env': 'UNDELIVERED_HMAC'},
                    'exits': {'url': other.url, 'secret_env': 'UNDELIVERED_HMAC'}}}))
    s.options = ['--webhook-routes', 'routes.json']
    s.begin(pause=0)
    s.orders(2)
    s.answered(1, 2)
    s.end('input')
    s.begin(pause=3)
    s.orders(4)
    s.answered(3, 4)
    assert s.end('input') == [NONE_MISSING] and named(s.screen) == [(1, 3)], s.screen
    assert s.receiver.wire == [(1, 204), (3, 204)] and other.wire == [(2, 204), (4, 204)], (s.receiver.wire, other.wire)
    said = s.says.when(IT[-1])
    assert s.receiver.times[1] - said >= 2.9 and other.times[1] - said >= 2.9, (said, s.receiver.times, other.times)


def a_day_at_its_end(scene):
    """The last trading day in front of today. The history goes up to half past three, and the feed is a file: the last half hour. The
    exit has been given at half past three; it comes when the day's last chart bar ends, by a later time or by the end of the stream."""
    day = now() // DAY * DAY - DAY
    while datetime.fromtimestamp(day / 1000, timezone.utc).weekday() > 4:
        day -= DAY
    (scene.folder / 'native.json').write_text(json.dumps({
        'run': {'session_key': 'the-end', 'run_number': 1},
        'clock': {'input_tf': '1', 'script_tf': '60', 'timezone': 'UTC', 'session': '0930-1600:23456', 'chart_timezone': 'UTC'},
        'instrument': {'ticker': 'MOCK', 'tickerid': 'TEST:MOCK', 'type': 'stock', 'currency': 'USD', 'basecurrency': 'USD',
                       'description': 'the end', 'volumetype': 'base'},
        'execution': {'initial_capital': 10000, 'point_value': 1, 'account_fx': 1, 'price_tick': 0.01, 'slippage_ticks': 0,
                      'fee_kind': 'Percent', 'fee_value': 0, 'quantity_grid': None, 'close_execution': 'NextEligiblePoint',
                      'max_abs_units': None, 'max_open_lots': None, 'allowed_open_directions': 3, 'initial_margin_fraction': None,
                      'closing_prints': True}}))
    minutes = [{'ts_open': day + (570 + k) * 60_000, 'o': 100, 'h': 101, 'l': 99, 'c': 100, 'v': 4} for k in range(390)]
    (scene.folder / 'warmup.csv').write_text('timestamp,open,high,low,close,volume\n' + ''.join(
        ','.join(map(str, minute.values())) + '\n' for minute in minutes[:360]))
    rows = [{'type': 'bar', 'bar': minute} for minute in minutes[360:]]
    if '--feed-complete' not in scene.options:
        rows.append({'type': 'time', 'ts': day + 961 * 60_000})
    (scene.folder / 'feed.jsonl').write_text(''.join(json.dumps(row) + '\n' for row in rows))


@scene
def what_waits_leaves_at_the_next_start(root):
    """Whatever has brought an old order: a bar, a trade, a line with several of them, a time alone, the end of the stream, or a run
    of the first versions. Ctrl-C keeps it back, and the same line again names it by its price and sends it, once. The end of a
    stream has no time of its own: it has that of the last price in front of it."""
    def one(kind):
        native = kind.startswith(('time', 'end'))
        s = Scene(root, 'waits-' + kind, begins=hours_ago(3), **(
            {'strategy': AT_THE_END, 'feed': 'feed.jsonl', 'chart': ('--native-config', 'native.json', '--mode', 'bars')} if native
            else {'chart': TRADES} if kind in ('trade', 'line') else {}))
        s.options += {'end': ['--feed-complete'], 'end-with-events': ['--feed-complete', '--order-events']}.get(kind, [])
        at = s.begins + 2 * BAR + (kind in ('bar', 'first-layout')) * BAR
        if native:
            a_day_at_its_end(s)
            at = json.loads((s.folder / 'feed.jsonl').read_text().splitlines()[29])['bar']['ts_open'] + (1 + (kind == 'time')) * 60_000
        s.begin(pause=0 if kind == 'first-layout' else 4)
        if kind == 'trade':
            s.trade(s.begins + BAR, s.begins + 2 * BAR)
        elif kind == 'line':
            s.trade(s.begins + BAR)
            s.trades_in_one_line(s.begins + 2 * BAR, s.begins + 2 * BAR + 1000)
        elif not native:
            s.orders(1)
        if kind == 'first-layout':
            s.answered(1)
            s.end('input')
            as_of_the_first_layout(s, 0)
            s.receiver.wire.clear()
            s.begin(pause=4)
            s.sees('it leaves by itself in 4 seconds')
        else:
            s.sees(IT[-1])
        told = s.end('ctrl-c')
        assert told[-3 if kind != 'first-layout' else 0].startswith('1 order never left') and s.receiver.wire == [], (kind, s.screen)
        s.begin(pause=4)
        wait_for(lambda: s.process.poll() is not None or s.receiver.wire)
        told = s.end('itself' if native else 'input')
        when = datetime.fromtimestamp(at / 1000, timezone.utc).strftime('%Y-%m-%d %H:%M, UTC')
        assert re.fullmatch(r'1 order never left, with a price that is \d+ (?:hour|day)s? old \(' + when + r"\): it leaves by itself in 4 "
                            r"seconds, at today's price\. Ctrl-C keeps it back\.", told[0]) and told[-1] == NONE_MISSING, (kind, s.screen)
        assert s.receiver.wire == [(1, 204)], (kind, s.receiver.wire)

    kinds = 'bar', 'trade', 'line', 'time', 'end', 'end-with-events', 'first-layout'
    with ThreadPoolExecutor(len(kinds)) as hands:
        for played in [hands.submit(one, kind) for kind in kinds]:
            played.result()


@scene
def an_old_trade_in_a_line_with_new_ones(root):
    """The feed hands in at once what it has missed, in one line, up to a trade from behind the start. An earlier trade of that line has
    carried the exit out, so the exit is old: it is named, by the oldest price of its line."""
    s = Scene(root, 'one-line', begins=hours_ago(1), chart=TRADES)
    s.begin(pause=0)
    s.trade(s.begins + BAR, s.begins + 2 * BAR)
    s.answered(1)
    s.end('input')
    s.begin(pause=3)
    wait_for(lambda: s.process.poll() is not None or 'before the first new input' in s.says.text())
    s.trades_in_one_line(s.begins + 3 * BAR, s.begins + 4 * BAR, now() + 1)
    s.holds(2)
    s.answered(2)
    assert s.end('input') == [NONE_MISSING] and named(s.screen) == [(1, 3)], s.screen
    when = datetime.fromtimestamp((s.begins + 3 * BAR) / 1000, timezone.utc).strftime('%Y-%m-%d %H:%M, UTC')
    assert f'old ({when}). It leaves in 3 seconds' in s.screen and [leg for _, leg in s.receiver.traded] == ['entry', 'exit'], s.screen
    assert s.receiver.times[1] - s.says.when(IT[-1]) >= 2.9


@scene
def begun_rightly(root):
    """In the middle of a bar, with a history up to the last one that is over. The order of the bar that still runs leaves at once
    and without a word, also if the history's last bar has decided it: no feed can have left that bar out. With single trades it can:
    there an earlier trade may have carried it out, for another ledger, so it is named, however new its price is. Once the ledger
    has sent an order, that is no question any more."""
    s = Scene(root, 'rightly', begins=the_running_bar() - 2 * BAR)
    begun = time.monotonic()
    s.begin()
    s.orders(2)
    s.answered(1, 2)
    assert time.monotonic() - begun < 25 and s.end('input') == [NONE_MISSING] and named(s.screen) == [], s.screen
    for chart, waits in ('bars', []), ('ticks', [(1, 2)]):
        s = Scene(root, 'decided-' + chart, begins=TO_COME + DAY, chart=('--script-tf', '3', '--mode', chart))
        with (s.folder / 'warmup.csv').open('a') as history:   # its last bar decides the first order
            history.write(','.join(map(str, s.bar(1).values())) + '\n')
        s.first = 1

        def hand_in(*bars):
            if chart == 'ticks':
                return s.trade(*(s.begins + k * BAR + 1 for k in bars))
            s.process.stdin.write(''.join(s.row() + '\n' for _ in bars))
            s.process.stdin.flush()
        s.begin(pause=2)
        hand_in(2)
        s.answered(1)
        hand_in(3, 4, 5)   # the third one decides the third order
        s.answered(2)
        assert s.end('input') == [NONE_MISSING] and named(s.screen) == waits, s.screen
        assert not waits or s.receiver.times[0] - s.says.when(IT[-1]) >= 1.9
        s.begin()
        hand_in(6)
        s.answered(3)
        assert s.end('input') == [NONE_MISSING] and named(s.screen) == [] and len(s.receiver.wire) == 3, s.screen


@scene
def a_short_stop(root):
    """Behind a stop of less than a minute a ledger that has sent goes on as ever: what is younger than a minute leaves at once and
    without a word. An older one is named, and from a ledger that has never sent one each is."""
    def play(name, age, has_sent):
        s = Scene(root, name, begins=hours_ago(1), chart=TRADES)
        if has_sent:
            s.begin(pause=0)
            s.trade(s.begins + BAR, s.begins + 2 * BAR)
            s.holds(1)
            s.answered(1)
            assert s.end('input') == [NONE_MISSING] and len(s.receiver.wire) == 1, s.screen
        s.begin(pause=2)
        s.trade(s.begins + (3 if has_sent else 1) * BAR, now() - age)
        s.holds(1 + has_sent)
        s.answered(1 + has_sent)
        assert s.end('input') == [NONE_MISSING] and len(s.receiver.wire) == 1 + has_sent, s.screen
        return named(s.screen)
    assert play('twenty-seconds', 20_000, True) == []
    assert play('ninety-seconds', 90_000, True) == [(1, 2)]
    assert play('never-sent', 20_000, False) == [(1, 2)]


@scene
def a_chart_of_a_day(root):
    """Its bar still runs. The entry has left with today's first trade. The same trades into a mistyped ledger: the order's bar isn't
    over, but its price is from before the start."""
    today = now() // DAY * DAY
    s = Scene(root, 'day', begins=today - 2 * DAY, chart=('--script-tf', '1D', '--mode', 'ticks'))
    trades = today - DAY + 36_000_000, today - DAY + 39_600_000, max(today, now() - 600_000)
    s.begin(pause=0)
    s.trade(*trades)
    s.holds(1)
    s.answered(1)
    s.end('input')
    s.another_ledger('life.sqlite3')
    s.begin()
    s.trade(*trades)
    s.holds(1)
    s.sees(IT[-1])
    assert s.end('ctrl-c') == [ONE_NEVER.format('when you start the same line again'), SETTLED, ANOTHER], s.screen
    assert named(s.screen) == [(1, 30)] and s.receiver.wire == [(1, 204)], s.screen


@scene
def the_switch_for_tests(root):
    """With 0 nothing is named and nothing waits, as before, and each start says so. What isn't a number of seconds is refused."""
    s = Scene(root, 'switch', begins=hours_ago(2))
    s.begin(pause=0)
    s.orders(2)
    s.answered(1, 2)
    assert s.end('input') == [NONE_MISSING] and named(s.screen) == [], s.screen
    assert f'pineforge-live: notice: {PAUSE}=0: orders that are late, or that may have arrived, leave at once.' in s.screen.splitlines(), s.screen
    for wrong in '31', '-1', 'ten', '3 ':
        s.begin(pause=wrong)
        s.end('input', 1)
        assert f'pineforge-live: {PAUSE} must be a whole number from 0 to 30' in s.screen.splitlines(), s.screen
    assert len(s.receiver.wire) == 2


@scene
def a_refused_start(root):
    """Whoever goes from a refusal to a new ledger has to hear what one does, and which orders haven't arrived. 2.0.2 said nothing of
    either. And whoever puts back what was changed goes on."""
    s = Scene(root, 'refused')
    s.begin()
    s.orders(3)
    s.answered(1, 2, 3)
    s.receiver.every = 'hold'
    s.orders(4)
    wait_for(lambda: s.receiver.wire[-1] == (4, 'hold'))
    end = s.end('ctrl-c')
    s.receiver.well()
    right, mark = s.options, len(s.receiver.wire)
    s.options = ['--webhook-url', s.receiver.url + '/2']
    s.begin()
    assert s.end('input', 1) == [A_NEW_ONE, *end] and OTHER_LINE in s.screen.splitlines(), s.screen
    s.options = right
    s.begin(pause=1)
    s.orders(5)
    s.answered(4, 5)
    assert s.end('input')[-1] == NONE_MISSING and sorted(s.receiver.wire[mark:]) == [(4, 204), (5, 204)], s.screen
    # A feed that hands in other prices than the ledger holds; a day off that is over already.
    bars, s.bars = s.bars, 0
    s.begin()
    s.process.stdin.write(json.dumps({'type': 'bar', 'bar': {**s.bar(1), 'c': 105}}) + '\n')
    s.process.stdin.flush()
    wait_for(lambda: s.process.poll() is not None)
    assert s.end('input', 1) == [A_NEW_ONE, NONE_MISSING], s.screen
    assert ("pineforge-live: input conflicts with committed prefix: input 0 of the feed isn't the one that this ledger holds. Put the old "
            'feed back and start the same line again, or begin anew; 0 actions not sent') in s.screen.splitlines(), s.screen
    s.bars = bars
    with closing(sqlite3.connect(s.folder / s.ledger)) as book:   # as if a day off had been named that was over already
        book.execute("UPDATE inputs SET state_hash='1' WHERE input_index=4")
        book.commit()
    s.begin()
    assert s.end('input', 1) == [A_NEW_ONE] and len(s.receiver.wire) == mark + 2, s.screen
    assert ("pineforge-live: native replay state/action count mismatch: with this line the ledger's own inputs don't give the same as before. "
            'Put back what you have changed, to the letter, such as a day off or a short day that has passed already, and start the old line '
            'again, or begin anew') in s.screen.splitlines(), s.screen


@scene
def a_run_that_has_ended(root):
    """`--feed-complete` closes a ledger for good. Its refusal says what a new one does, and that nothing is missing."""
    s = Scene(root, 'complete')
    s.begin('--feed-complete')
    s.orders(2)
    s.answered(1, 2)
    s.end('input')
    count = len(s.receiver.wire)
    s.begin()
    s.process.stdin.write(s.row() + '\n')
    s.process.stdin.flush()
    wait_for(lambda: s.process.poll() is not None)
    assert s.end('input', 1) == [A_NEW_ONE, NONE_MISSING] and len(s.receiver.wire) == count, s.screen
    assert 'pineforge-live: this ledger is final: its stream ended after input 4; start a new ledger to continue' in s.screen.splitlines(), s.screen


@scene
def a_bar_is_missing(root):
    """The most usual stop of all. The screen says what helps this run, and that the ledger goes on by it."""
    s = Scene(root, 'gap')
    s.begin()
    s.orders(1)
    s.answered(1)
    s.row()   # this one is lost
    s.process.stdin.write(s.row() + '\n')
    s.process.stdin.flush()
    wait_for(lambda: s.process.poll() is not None)
    told = s.end('input', 1)
    assert told == [NONE_MISSING] and 'In this program that is: the same line again, with --syminfo session_holidays=' in s.screen, s.screen
    assert 'hand in the missing bars and start the same line again; 0 actions not sent' in s.screen, s.screen
    s.bars = 2
    s.begin()
    s.orders(3)
    s.answered(3)
    assert s.end('input') == [NONE_MISSING] and sorted(s.receiver.wire) == [(1, 204), (2, 204), (3, 204)], s.screen


@scene
def the_disk_says_no(root):
    """The run stops when its ledger can't be written. 2.0.2 said no more than that; SQLite's own reason stands behind it now."""
    s = Scene(root, 'disk')
    s.begin(signals=False)   # python has none for a file that may not grow: the write is refused then, as on a full disk
    s.orders(1)
    s.answered(1)
    size = max((s.folder / name).stat().st_size for name in (s.ledger, s.ledger + '-wal'))
    resource.prlimit(s.process.pid, resource.RLIMIT_FSIZE, (size, size))
    try:
        while s.process.poll() is None:
            s.process.stdin.write(s.row() + '\n')
            s.process.stdin.flush()
    except BrokenPipeError:
        pass
    s.process.stdin = None
    s.end('input', 1)
    assert re.search(r'pineforge-live: native ledger database operation failed: SQLite \d+, (disk I/O error|database or disk is full)', s.screen), s.screen


def the_line_in_an_earlier_program(root):
    """Whoever types the line where an earlier program answers sends nothing."""
    s = Scene(root, 'earlier', routes={'delivery': {}})
    s.receiver.plan = {2: [500]}
    s.begin()
    s.orders(4)
    told = s.end('input')
    s.receiver.well()
    mark = len(s.receiver.wire)
    assert s.status() == told
    counted = s.counted
    assert s.status(earlier) == [] and s.counted == counted   # what a program reads: byte for byte the same
    shows, line = told[3].replace(runner, earlier), told[-1].replace(runner, earlier)
    assert shows != told[3] and line != told[-1]
    assert s.numbers(shows) == [2, 3, 4] and s.type(shows).stdout == s.type(told[3]).stdout
    done = s.type(line, code=1)
    assert 'unknown option: --undelivered-only' in done.stderr and len(s.receiver.wire) == mark
    s.type(told[-1])
    assert s.receiver.wire[mark:] == [(2, 204)]


def beside_an_earlier_program(root):
    s = Scene(root, 'earlier-control', routes={'delivery': {}}, program=earlier)
    s.receiver.plan = {3: [500]}
    s.begin('--control-dir', 'control')
    s.orders(5)
    s.answered(*range(1, 6))
    s.receiver.well()
    mark = len(s.receiver.wire)
    for choice in ((), ('--undelivered-only',)):
        assert counts(s.ask(*choice, '--control-dir', 'control'))['queued'] is True
        wait_for(lambda: s.query("SELECT COUNT(*) FROM delivery_log WHERE request_id<>'' AND phase='completed'") == [(1,)])
    s.orders(6)
    s.answered(6)
    s.end('input')
    assert s.receiver.wire[mark:] == [(3, 204), (6, 204)], s.receiver.wire[mark:]


def the_ledger_goes_on(root):
    """Begun with one program, stopped, on with the other one, and back: as if there had been one alone."""
    found = {}
    for name, programs in (('earlier alone', 4 * [earlier]), ('new alone', 4 * [runner]),
                           ('begun by the earlier', [earlier, runner, earlier, runner]),
                           ('begun by the new', [runner, earlier, runner, earlier])):
        s = Scene(root, 'both-' + name.replace(' ', '-'), routes={'delivery': {}})
        s.receiver.plan = {5: [500]}
        for k, program in enumerate(programs):
            s.begin(program=program)
            s.orders(3 * (k + 1))
            s.answered(*range(1, 3 * (k + 1) + 1))
            s.end(('input', 'ctrl-c', 'error', 'input')[k], (0, 0, 1, 0)[k])
        report = subprocess.run([earlier, 'report', '--ledger', s.ledger], cwd=s.folder, capture_output=True, text=True)
        assert report.returncode == 0, report.stderr
        identity = s.deployment()
        plain = lambda text: re.sub(r'"(event_id|delivery_id)":"[0-9a-f]{64}"', '', text).replace(identity, 'D')
        found[name] = {'orders': [plain(text) for text, in s.query('SELECT payload FROM events ORDER BY ordinal')],
                       'inputs': s.query('SELECT * FROM inputs ORDER BY input_index'),
                       'arrived': s.receiver.wire, 'report': plain(report.stdout),
                       'form': s.query('SELECT type,name,tbl_name,sql FROM sqlite_master ORDER BY type,name'),
                       'log': s.query('SELECT target_id,attempt,phase,http_status,error_category,success FROM delivery_log ORDER BY log_id'),
                       'state': s.query('SELECT ordinal,target_id,pending,unsent,has_log,completed FROM delivery_state ORDER BY ordinal'),
                       'targets': s.query('SELECT target_id,pending_count,unsent_count,legacy_sent,sent,failed FROM delivery_targets')}
        assert len(found[name]['orders']) == 12 and s.receiver.wire[4] == (5, 500), found[name]
        assert all(len(same) == 1 for same in s.receiver.identities.values())
    for name, one in found.items():
        for part, value in one.items():
            assert value == found['earlier alone'][part], (name, part)


if earlier:
    SCENES += [the_line_in_an_earlier_program, beside_an_earlier_program, the_ledger_goes_on]


def play(one, root):
    begun = time.monotonic()
    try:
        one(root)
        return f'PASS {one.__name__} ({time.monotonic() - begun:.1f} s)'
    except Exception as error:   # the others go on
        frame = error.__traceback__
        while frame.tb_next and frame.tb_next.tb_frame.f_code.co_filename == __file__:
            frame = frame.tb_next
        return f'FAIL {one.__name__}, line {frame.tb_lineno}: {type(error).__name__}: {error}'


chosen = os.environ.get('SCENES', '').split()
# Some scenes wait their thirty seconds, one after the other a minute long: these begin first, and eight play at once.
SCENES.sort(key=lambda one: one.__name__ not in ('an_order_would_come_more_than_once', 'a_receiver_that_forgets',
                                               'a_request_that_a_stop_cuts_off', 'an_old_one_does_not_ride_along'))
with tempfile.TemporaryDirectory(prefix='pineforge-undelivered-e2e-') as directory, ThreadPoolExecutor(8) as pool:
    results = []
    for result in pool.map(lambda one: play(one, Path(directory)), [one for one in SCENES if not chosen or one.__name__ in chosen]):
        print(result, flush=True)
        results.append(result)
failed = sum(result.startswith('FAIL') for result in results)
print(f'{len(results) - failed} of {len(results)} scenes', flush=True)
sys.exit(1 if failed else 0)
