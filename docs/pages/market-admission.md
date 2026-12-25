# Market admission {#market_admission}

An entry or a plain order of a script is judged at its call, by the rules of
[the order machine](@ref order_machine):

- The call first meets the waiting order of its id. It leaves that order as it
  is, changes it or takes its place. It cannot change its side (rule 5).
- An entry asks the direction limit, the `pyramiding` limit and the position
  cap. A plain order asks none of them (rule 4).
- The account must be able to pay for what the order leaves open. An entry that
  costs too much keeps only the units that close the other side (rule 19).
- While a risk limit blocks trading, new entries and plain orders place nothing
  (rule 22).

The order keeps the money, the rate and the units of its call. With them the
price of a market order and of a stop is tested again where it fills, and that
of every order at an open (rule 20). Closes and exits are never tested for
money.

The engine once kept a log of admitted orders with their later reviews. That
log has been removed. `pf_pending_order_v1_t` keeps its places:
`market_admission_observation_requested_quantity` holds the units that the call
asked for, and every other `market_admission_*` field is zero.
