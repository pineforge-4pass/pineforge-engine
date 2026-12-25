# Market profiles

Each `NAME.json` in this folder is a market profile: the facts of one kind of market, to
choose with `--market-profile NAME`. How it counts beside your own values stands in
[The facts of a market](../../../docs/pages/configuration.md#market_facts).

```json
{
  "profile": {
    "name": "Which market this is, in a few words",
    "checked": "2030-01-05",
    "days_off_until": "2030-12-31",
    "source": "Where the facts come from"
  },
  "syminfo": {
    "type": "stock",
    "timezone": "America/New_York",
    "session": "0930-1600",
    "mintick": 0.01,
    "session_holidays": [20300101, 20300121],
    "session_corrections": [[20300703, "0930-1300"]]
  }
}
```

- The name of the file is the name of the profile: small letters, digits and `-`.
- `checked` is the day on which somebody compared the facts with their source, and
  `days_off_until` the last day that the lists of days cover. A profile without days off has
  `null` there and neither list. A run with it takes every weekday for a trading day.
- `syminfo` has the form of [a symbol's file](../../../docker/README.md#instrument-metadata-pineforge_syminfo).
  Only what holds for every symbol of the market belongs there: no `tickerid`, nothing about
  a feed, such as `closing_prints`, and nothing about an account.
- Both lists of days are sorted by date. A live run goes on with its ledger when a day that
  lies ahead of it joins them. Other hours, another price step or another day in the past stop
  such a run at its next start, so change them only to mend a mistake.
