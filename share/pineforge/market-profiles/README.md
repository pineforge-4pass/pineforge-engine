# Market profiles

Each `NAME.json` in this folder is a market profile: the facts of one kind of market, to
choose with `--market-profile NAME`. It is for a price file that you bring; no prices come
with it. How it counts beside your own values stands in
[The facts of a market](../../../docs/pages/configuration.md#the-facts-of-a-market-market_facts).

```json
{
  "profile": {
    "name": "Which market this is, in a few words",
    "checked": "2030-01-05",
    "days_off_until": "2030-12-31",
    "closed_at_short_notice": [20300121],
    "source": "Where the facts come from"
  },
  "syminfo": {
    "type": "stock",
    "timezone": "America/New_York",
    "session": "0930-1600:23456",
    "mintick": 0.01,
    "session_holidays": [20300101, 20300121],
    "session_corrections": [[20300703, "0930-1300"]]
  }
}
```

- The name of the file is the name of the profile: small letters, digits and `-`.
- `checked` is the day on which somebody compared the facts with their source, and
  `days_off_until` the last day that the lists of days cover. A profile without days off has
  `null` there and neither list. A live run counts each weekday as a trading day then; over
  history the bars of most markets show the days off, but not those with some hours of
  trading. Every run with such a profile says so. The list holds these holidays, too, from its
  first year on. For the years ahead of it a run says what it lacks.
  The first trading day behind `days_off_until` can stand in `session_corrections`, when its
  night begins ahead of it.
- `closed_at_short_notice` lists the days on which the exchange closed, or closed early,
  although its calendar had them open, as for a typhoon. It is information only; the engine
  does not read it. Most of these dates also stand in `session_holidays` or
  `session_corrections`. A date that stands in neither runs as an ordinary trading day, so
  the evening before it keeps its own daily bar. A market without such a day has an empty list.
- Some profiles take days from an open list, and their `source` names it with its version. Its
  licence and its notice stand here beside them, as `LIST-VERSION-LICENSE` and
  `LIST-VERSION-NOTICE`, and go into every installation with them.
- `syminfo` has the form of [a symbol's file](../../../docker/README.md#instrument-metadata-pineforge_syminfo),
  but no table `syminfo_metadata`: each value stands under its own name.
  Only what holds for every symbol of the market belongs there: no `tickerid`, nothing about
  a feed, such as `closing_prints`, and nothing about an account.
- A market with early and late trading can have two profiles, one for its regular hours alone
  and one with all of them. Each names the other in its head, as `"sister": "NAME"`. The
  `name` of each says for which file it is, because the list of the profiles shows it. The
  second one has `session_kind` `extended`, the `regular_hours`, and the hours of the whole day
  in `session`. A run whose bars fit the other one names it, and so does a run with the second
  one on a chart of days or longer. No other profile has a `sister`.
- `mintick` is the number that a script reads as `syminfo.mintick` on TradingView. Beside a
  `variable_tick_size` it is a number of its own, not the first step of that table.
- Days off stand in `session_holidays`, never as `DAYOFF` in `session_corrections`: a user's own
  session takes the second list away.
- Both lists of days are sorted by date. A live run that goes on with its ledger takes from a
  changed profile the days from that of its last bar on, and keeps all other facts as it began
  with them. So other hours, another price step or a mended day in the past reach new ledgers
  alone.
