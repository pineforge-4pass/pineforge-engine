#!/usr/bin/env python3
"""examples/receiver.py is ended and started again in its worst moments, and its act() fails: each order goes out once and in turn.

Usage: test_example_receiver.py [path of receiver.py]. It sends the messages itself, on this machine; no broker, no pineforge-live."""
import atexit, hashlib, hmac, json, os, random, socket, sqlite3, subprocess, sys, tempfile, time, urllib.error, urllib.request
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

RECEIVER = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "examples" / "receiver.py"
WORD = "a word of this test"
MANY_ADDRESSES = sys.platform == "linux"   # a Mac has only 127.0.0.1
# the example as it is, with an act() that writes down which order it was given
START = """import importlib.util, os, sys, time
spec = importlib.util.spec_from_file_location("receiver", sys.argv[1])
receiver = importlib.util.module_from_spec(spec)
spec.loader.exec_module(receiver)
def act(message):
    with open("acted.txt", "a") as file:
        file.write(f"{message['sequence']}\\n")
    if message["order"]["contracts"] == 13:
        raise KeyError("a slip behind the broker's call")
    if message["order"]["contracts"] == 14:
        time.sleep(60)
    if message["order"]["contracts"] == 15 and len(open("acted.txt").read().split()) < 5:
        raise TimeoutError("no answer")
receiver.act, receiver.SECONDS_BETWEEN = act, 0
receiver.EXITS_GO_AGAIN = "exits" in os.environ
receiver.main(sys.argv[2:])
"""


class Running:
    def __init__(self, folder, *before, **switch):
        self.folder, self.switch = Path(folder), switch
        (self.folder / "start.py").write_text(START)
        self.address = "127.%d.%d.%d" % tuple(random.randrange(1, 255) for _ in range(3)) if MANY_ADDRESSES else "127.0.0.1"
        with socket.socket() as free:
            free.bind((self.address, 0))
            self.port = free.getsockname()[1]
        if before:
            self.type(*before)
        self.start()

    def start(self):
        self.one = subprocess.Popen([sys.executable, "start.py", str(RECEIVER), f"{self.address}:{self.port}"], cwd=self.folder, env={**os.environ, "MY_WEBHOOK_SECRET": WORD, **self.switch}, stderr=open(self.folder / "cries.txt", "a"))
        atexit.register(self.one.kill)
        until(lambda: self.answers(), "the receiver starts")

    def answers(self):
        try:
            socket.create_connection((self.address, self.port), 1).close()
            return True
        except OSError:
            return False

    def end(self):
        self.one.kill()
        self.one.wait()

    def type(self, *words):
        subprocess.run([sys.executable, "start.py", str(RECEIVER), *words], cwd=self.folder, check=True)

    def send(self, number, word=WORD, contracts=1):
        side = "sell" if (number - 1) // 2 % 2 == 0 else "buy"
        body = json.dumps({"deployment": "test", "sequence": number, "timestamp": number, "symbol": "TEST", "order": {"leg": "exit" if number % 2 else "entry", "action": side, "contracts": contracts, "reduce_only": number % 2 == 1}}).encode()
        request = urllib.request.Request(f"http://{self.address}:{self.port}/", body, {"X-PineForge-Signature": "sha256=" + hmac.new(word.encode(), body, hashlib.sha256).hexdigest()})
        try:
            return urllib.request.urlopen(request, timeout=10).status
        except urllib.error.HTTPError as error:
            return error.code
        except (urllib.error.URLError, ConnectionError):
            return "no answer"

    def done(self, state="done"):   # how many orders it has written down as done
        book = sqlite3.connect(f"file:{self.folder / 'orders.db'}?mode=ro", uri=True, timeout=10)
        try:
            return book.execute("select count(*) from orders where state = ?", (state,)).fetchone()[0]
        finally:
            book.close()

    def cries(self):
        return (self.folder / "cries.txt").read_text()

    def acted(self):
        file = self.folder / "acted.txt"
        return [int(line) for line in file.read_text().split()] if file.exists() else []


def until(true, what):
    end = time.time() + 20
    while not true():
        if time.time() > end:
            sys.exit(f"FAILED: {what}")
        time.sleep(0.02)


def expect(got, want, what):
    if got != want:
        sys.exit(f"FAILED: {what}: {got}, expected {want}")


def ended_when_the_exit_comes(folder):
    run = Running(folder)
    expect([run.send(n) for n in range(1, 7)], [200] * 6, "the first six orders")
    until(lambda: run.done() == 6, "the first six orders are done")
    run.end()
    expect(run.send(7), "no answer", "order 7 meets a closed line")
    run.start()
    expect(run.send(8), 200, "order 8 in front of order 7")
    time.sleep(0.3)
    expect(run.acted(), [1, 2, 3, 4, 5, 6], "order 8 waits for order 7")
    expect(run.send(7), 200, "order 7 a second time")
    until(lambda: len(run.acted()) >= 8, "orders 7 and 8")
    expect(run.acted(), [1, 2, 3, 4, 5, 6, 7, 8], "each order once and in turn")
    run.end()


def ended_while_an_order_waits(folder):
    run = Running(folder)
    expect([run.send(n) for n in (1, 2, 3, 4, 5, 6, 8)], [200] * 7, "order 8 is answered and waits for order 7")
    until(lambda: run.done() == 6, "the first six orders are done")
    run.end()
    run.start()
    expect(run.send(7, "another word"), 401, "a message signed with another word")
    time.sleep(0.3)
    expect(run.acted(), [1, 2, 3, 4, 5, 6], "it is not written down, order 8 still waits")
    expect(run.send(7), 200, "order 7")
    until(lambda: len(run.acted()) >= 8, "orders 7 and 8")
    expect([run.send(7), run.send(8)], [200, 200], "both a second time")
    time.sleep(0.3)
    expect(run.acted(), [1, 2, 3, 4, 5, 6, 7, 8], "each order once and in turn")
    run.end()


def put_in_front_of_a_run_that_is_going_on(folder):
    run = Running(folder, "--after", "test", "7")
    expect([run.send(7), run.send(6), run.send(8)], [200, 200, 200], "orders 7 and 6 once more, then 8")
    until(lambda: run.done() == 2, "order 8")
    expect(run.acted(), [8], "only what lies behind order 7")
    expect(run.done("waiting"), 0, "orders 7 and 6 are left alone")
    cries = run.cries().splitlines()
    expect([len(cries), "Have you begun a new ledger?" in cries[0]], [1, True], "it says once that it leaves orders 7 and 6 alone")
    run.end()


def a_new_ledger(folder):
    run = Running(folder)
    expect([run.send(n) for n in (1, 2, 3)], [200] * 3, "three orders")
    until(lambda: run.done() == 3, "all three")
    expect([run.send(1, contracts=2), run.send(4), run.send(1)], [409] * 3, "number 1 comes with another order in it, then number 4: nothing of this run is taken any more")
    run.end()
    run.start()
    expect(run.send(5), 409, "the same when it is started again")
    time.sleep(0.3)
    expect(run.acted(), [1, 2, 3], "nothing goes out")
    run.end()


def after_typed_late(folder):
    run = Running(folder)
    expect([run.send(11), run.send(12)], [200, 200], "orders 11 and 12 of a run that began before")
    run.type("--after", "test", "12")
    expect(run.send(13), 200, "order 13")
    until(lambda: run.acted() == [13], "only what lies behind order 12")
    expect(run.done("waiting"), 0, "nothing is left waiting")
    run.end()


def exits_go_again_by_themselves(folder):
    run = Running(folder, exits="1")
    expect([run.send(1), run.send(2), run.send(3, contracts=15), run.send(4)], [200] * 4, "four orders, act() fails twice behind the third, an exit")
    until(lambda: run.done() == 4, "all four")
    expect(run.acted(), [1, 2, 3, 3, 3, 4], "the exit goes until the broker answers, then the entry behind it")
    run.end()


def nobody_knows(folder, contracts, how, after, **switch):
    run = Running(folder, **switch)
    silent = socket.create_connection((run.address, run.port))   # a line that opens and says nothing holds nobody up
    expect([run.send(1), run.send(2, contracts=contracts), run.send(3)], [200, 200, 200], "three orders, the second one goes wrong")
    until(lambda: run.acted() == [1, 2], "the broker has order 2")
    if contracts == 14:
        run.end()
        run.start()
    until(lambda: "NOBODY KNOWS" in run.cries(), "it says that nobody knows")
    expect(run.send(4), 200, "one more order, it looks at once")
    time.sleep(0.3)
    expect(run.acted(), [1, 2], "order 2 is not sent again, and nothing passes it")
    run.type(how, "test", "2")
    until(lambda: run.acted() == after, f"{how}: {after}")
    silent.close()
    run.end()


def act_fails_behind_the_order(folder):
    nobody_knows(folder, 13, "--done", [1, 2, 3, 4])


def an_entry_waits_with_the_switch_on(folder):
    nobody_knows(folder, 13, "--done", [1, 2, 3, 4], exits="1")


def ended_while_act_runs(folder):
    nobody_knows(folder, 14, "--again", [1, 2, 2])


SCENES = (ended_when_the_exit_comes, ended_while_an_order_waits, put_in_front_of_a_run_that_is_going_on, a_new_ledger, after_typed_late, act_fails_behind_the_order, ended_while_act_runs, exits_go_again_by_themselves,
          an_entry_waits_with_the_switch_on)


def play(scene):
    with tempfile.TemporaryDirectory() as folder:
        scene(folder)
    return f"{scene.__name__}: right"


with ThreadPoolExecutor(len(SCENES) if MANY_ADDRESSES else 1) as pool:   # side by side, each with an address of its own
    for line in pool.map(play, SCENES):
        print(line)
