# Exit-leg lifecycle {#exit_leg_lifecycle}

`strategy.exit` gives every lot it covers one exit with up to two orders, a
limit and a stop. The stop stands at the nearer of the fixed stop and the
trail's stop. When one order fills, the other goes. The rules are those of
[the order machine](../order-machine.md):

- An exit covers the matching lots that are open and those that open while the
  call lasts. Without a matching lot it waits for its entry (rule 9).
- The exits of a lot claim its units in their order, and each gets what the
  earlier ones leave (rule 10).
- A repeated call that changes nothing leaves the order in its place. A new
  price or new units send it to the back of the queue (rule 11).
- A trail keeps its start and its best price until the start changes, the exit
  is cancelled or it loses its claim (rule 12).
- A close or a margin call puts the exits of its lots to sleep. Their orders go
  and the call stays. An exit that wakes gets a new order (rules 7, 10, 11, 21).
- An exit id that takes units is spent on that lot (rule 9).

An exit whose prices are all missing keeps its claim and never trades (rule 9).

`OrderLink::exit` (`src/source/order_link_calls.cpp:437`) takes the call. The
machine puts an exit on a lot in `attach` (`src/order_machine.cpp:5467`), shares
out the units in `review` (`src/order_machine.cpp:5405`) and makes the orders in
`make` (`src/order_machine.cpp:5257`).

The engine once kept a second record of every leg, with its own generations,
suspensions and obligations. That class has been removed. The
[pending-order record](exit-leg-lifecycle-reflection.md) keeps its places.
