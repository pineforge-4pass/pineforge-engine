#!/usr/bin/env python3
"""A receiver for the orders of pineforge-live: it hands each order to act() in the order in which the run made them.

Orders that leave at one moment can arrive the other way round: the exit and the entry of a turn, or an entry and its own
stop when both are met in one bar. It listens on this machine alone, and every message is checked by its signature before
it is written down.

We have never tested pineforge-live with an order at a real broker. act() below only shows an order: nothing goes to
your broker until you have written it. What act() raises says what happens then:
  Refused      your broker has said no. The program tells you and goes on with the next order. If it was an exit, your
               position may still be open: look there.
  NotSent      the order has certainly not left, the line is down for example: it is tried again every second.
  any other    NOBODY KNOWS WHETHER YOUR BROKER HAS THE ORDER, be it a line that broke or a slip behind the call. It is not
               sent again, nothing behind it goes out, no exit either, and the program tells you once a minute until you
               have looked and typed one of these beside it, in the same folder:
                 python3 receiver.py --done DEPLOYMENT NUMBER         the broker has it: go on with the next one
                 python3 receiver.py --again DEPLOYMENT NUMBER        it hasn't: send it once more
               The same when this program is ended while act() runs, and is started again. For exits EXITS_GO_AGAIN below
               can change that.
If your broker takes an order number of yours and refuses the same one a second time, give it the message's event_id (it has
64 signs; the first 32 will do). A new ledger on the same history file has the same event_ids as the old one: put the old
run's bars behind the history, and they are new ones.

Start it with the word that signs your messages; the run needs the same one (--webhook-secret-env MY_WEBHOOK_SECRET, or
"secret_env": "MY_WEBHOOK_SECRET" in the routes file):
  MY_WEBHOOK_SECRET='a long word of your own' python3 receiver.py [address:port]        without an address 127.0.0.1:8787
  python3 receiver.py --unsigned [address:port]        for a run that signs nothing: then whoever reaches it can send orders
  python3 receiver.py --after DEPLOYMENT NUMBER        for a run that is going on: you have had its messages up to this number
It needs every order of a run: if the rules of a routes file send some of them elsewhere, it waits for them for good.
An order that didn't arrive shows when the next one comes. IF IT WAS THE LAST ONE NOTHING SHOWS IT, and your account stays
as it is. So start the run with --control-dir FOLDER (first: mkdir -m 700 FOLDER), and let this go on beside it, with the same
word: every minute it sends once more whatever has failed.
  while sleep 60; do pineforge-live redeliver --ledger FILE --deployment DEPLOYMENT --target default --failed-only --control-dir FOLDER; done
The orders are kept in orders.db, in the folder in which you start it. To try the same run again, take that file away.
"""
import hashlib, hmac, json, os, sqlite3, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# Set it to True if your broker refuses a second order with the same number, or takes `reduce_only`: then an exit of which
# nobody knows goes again by itself until the broker answers. An entry always waits for you. Without either, a second exit can
# open a position the other way; with `reduce_only` alone, the exit of a part can close more than its part.
EXITS_GO_AGAIN = False
SECONDS_BETWEEN = 5   # two tries of such an exit


class Refused(Exception):
    pass


class NotSent(Exception):
    pass


def act(message):
    """Your broker's call. An order that was missing and comes later goes out here at once, and so do those behind it, at
    whatever price there is then. How old is it? message["timestamp"] is the time of its price, in milliseconds:
      age = time.time() - message["timestamp"] / 1000
    If you want no old entry, leave it out here (if order["leg"] == "entry" and age > ...: return), but never an exit.
    With --mode bars an order of 2.0.2 is a whole chart bar old whenever it comes, so take more than that.
    Give the call a time limit: as long as it runs, nothing behind it goes out. If you let it ask your broker whether an
    order is there already: some show it only seconds later, so ask for a while, not once."""
    order = message["order"]
    print("order", message["sequence"], order["action"], order["contracts"], message["symbol"], "reduce only" if order["reduce_only"] else "", flush=True)


def cry(text):
    """a mail, a message to your phone: whatever wakes you"""
    print(time.strftime("%H:%M:%S"), text, file=sys.stderr, flush=True)


book = sqlite3.connect("orders.db", isolation_level=None, check_same_thread=False, timeout=30)
one_at_a_time, news, said, tried, acting, word = threading.RLock(), threading.Event(), {}, {}, [], os.environ.get("MY_WEBHOOK_SECRET", "").encode()


def tell(text, about=None):
    """at once, and then once a minute as long as it is so"""
    if time.time() - said.get(about or text, 0) >= 60:
        said[about or text] = time.time()
        try:
            cry(text)
        except Exception as error:   # your cry() has failed: at least this machine's screen has it
            print(text, "| and cry() has failed:", repr(error), file=sys.stderr, flush=True)


def ask(question, *values):
    try:
        with one_at_a_time:
            return book.execute(question, values).fetchall()
    except sqlite3.Error as error:
        tell(f"orders.db in {os.getcwd()} can't be read or written, nothing goes out until it can: {error}", "orders.db")
        raise


ask("create table if not exists orders (run text, number integer, body text, state text, came real, primary key (run, number))")


def act_in_turn():
    for (run,) in ask("select distinct run from orders where state in ('waiting', 'sending', 'another')"):
        if ask("select 1 from orders where run = ? and state = 'another'", run):
            tell(f"RUN {run} HAS BEGUN ANEW: an order has come with a number that is kept here, and it is another one. Nothing of this run goes out any more. End this program, look at your account, take the orders.db in {os.getcwd()} away and start it again; what has come meanwhile comes once more by `redeliver`, see the text at the top", (run, "another"))
            continue
        while True:
            number = ask("select coalesce(max(number), 0) + 1 from orders where run = ? and state in ('done', 'refused')", run)[0][0]
            row = ask("select body, state from orders where run = ? and number = ?", run, number)
            if not row:   # the next number isn't there: either all are done, or one is missing
                first, since = ask("select min(number), min(came) from orders where run = ? and state = 'waiting' and number > ?", run, number)[0]
                if first and time.time() - since > 20:
                    begun = f". DID THIS RUN BEGIN BEFORE THIS PROGRAM? Then type, in {os.getcwd()}: python3 receiver.py --after {run} {first - 1}   (those that wait go out then; with a higher number those up to it are left out)"
                    tell(f"order {number} of run {run} is missing, the later ones wait for it (or do your routes send it elsewhere?): pineforge-live redeliver --ledger FILE --deployment {run} --target default --failed-only --control-dir FOLDER   (the run's own folder; a run without one has to be stopped first){begun if number == 1 else ''}", (run, number, "missing"))
                break
            message, state = json.loads(row[0][0]), row[0][1]
            again, an_exit = EXITS_GO_AGAIN and message["order"]["reduce_only"], message["order"]["leg"] == "exit"
            if state == "sending" and not again:
                tell(f"ORDER {number} OF RUN {run}: NOBODY KNOWS WHETHER YOUR BROKER HAS IT, and nothing behind it goes out, no exit either. Look there, then type, in {os.getcwd()}: python3 receiver.py --done {run} {number}   if it has it, or --again {run} {number}   if it hasn't", (run, number, "nobody knows"))
                break
            if state == "sending" and time.time() - tried.get(run, 0) < SECONDS_BETWEEN:
                break
            ask("update orders set state = 'sending' where run = ? and number = ?", run, number)   # written down before it leaves
            tried[run] = time.time()
            acting[:] = [tried[run], f"order {number} of run {run}"]
            try:
                act(message)
                state = "done"
            except Refused as error:
                tell(f"{'THE BROKER SAYS NO TO AN EXIT, YOUR POSITION MAY STILL BE OPEN' if an_exit else 'the broker says no'}: order {number} of run {run}: {error}")
                state = "refused"
            except NotSent as error:
                tell(f"order {number} of run {run} has not left, I try again every second, the later ones wait: {error}", (run, number, "not sent"))
                state = "waiting"
            except Exception as error:
                tell(f"order {number} of run {run}: act() has failed{f', this exit goes again every {SECONDS_BETWEEN} seconds' if again else ''}: {error!r}", (run, number, "failed"))
                state = "sending"
            acting.clear()
            ask("update orders set state = ? where run = ? and number = ?", state, run, number)
            if state in ("waiting", "sending"):
                break   # the next look is a second away


def watch():
    while True:
        time.sleep(5)
        now = tuple(acting)   # a copy: act_in_turn() clears it meanwhile
        if now and time.time() - now[0] > 60:
            tell(f"act() has been busy with {now[1]} for a minute and more: nothing behind it goes out", now[1])


class Receiver(BaseHTTPRequestHandler):
    timeout = 10   # a line that opens and says nothing is closed

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        if word and not hmac.compare_digest(self.headers.get("X-PineForge-Signature") or "", "sha256=" + hmac.new(word, body, hashlib.sha256).hexdigest()):
            tell("a message without the right signature: I leave it. Does the run have the same word?")
            return self.answer(401)
        message, body = json.loads(body), body.decode()
        run, number, _ = message["deployment"], message["sequence"], (message["order"]["leg"], message["order"]["reduce_only"])
        with one_at_a_time:
            last = ask("select coalesce(max(number), 0) from orders where run = ? and state in ('done', 'refused')", run)[0][0]
            kept = ask("select body from orders where run = ? and number = ?", run, number)
            another = ask("select 1 from orders where run = ? and state = 'another'", run)
            if kept and kept[0][0] and kept[0][0] != body and not another:   # a new ledger: these orders belong to another run than those that are done
                another = ask("insert into orders values (?, -1, '', 'another', ?)", run, time.time()) or True
            if not another and not kept and number > last:   # what isn't above the last one done has been acted on: the run may send it again
                ask("insert into orders values (?, ?, ?, 'waiting', ?)", run, number, body, time.time())   # kept before the 200 goes out
        if another:
            news.set()
            return self.answer(409)
        if number <= last and not (kept and kept[0][0]):
            tell(f"run {run}: orders from before your --after come once more, I leave them. Have you begun a new ledger? Then begin with a new orders.db")
        self.answer(200)
        news.set()

    def answer(self, code):
        self.send_response(code)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def log_message(self, *words):
        pass


class Server(ThreadingHTTPServer):
    daemon_threads, request_queue_size = True, 128


def typed(what, run, number):
    """what a person types while the program runs: both read the same orders.db"""
    if what == "--after":
        ask("insert or ignore into orders values (?, ?, '', 'done', 0)", run, number)
        ask("update orders set state = 'done' where run = ? and number <= ?", run, number)
        print(f"run {run}: its orders up to {number} count as done, in the orders.db in {os.getcwd()}")
    elif ask("select 1 from orders where run = ? and number = ? and state = 'sending'", run, number):
        ask("update orders set state = ? where run = ? and number = ?", "done" if what == "--done" else "waiting", run, number)
    else:
        sys.exit(f"order {number} of run {run} isn't one of which nobody knows, by the orders.db in {os.getcwd()}")


def main(words):
    if len(words) == 3 and words[0] in ("--after", "--done", "--again") and words[2].isdigit():
        return typed(words[0], words[1], int(words[2]))
    where = [w for w in words if w != "--unsigned"]
    address, _, port = (where[0] if where else "127.0.0.1:8787").rpartition(":")
    if len(where) > 1 or not port.isdigit():
        sys.exit(__doc__)
    if not word and "--unsigned" not in words:
        sys.exit("MY_WEBHOOK_SECRET is empty: give the word that your run signs with, or --unsigned")
    server = Server((address or "127.0.0.1", int(port)), Receiver)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    threading.Thread(target=watch, daemon=True).start()
    while True:   # behind each message, and once a second
        try:
            act_in_turn()
        except sqlite3.Error:   # ask() has told it: the next look is a second away
            pass
        news.wait(1)
        news.clear()


if __name__ == "__main__":
    main(sys.argv[1:])
