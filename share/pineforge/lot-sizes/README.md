# Lot sizes

`binance.json` has the lot size of Binance's symbols, each under the name that TradingView
gives it: the number that a script reads there as `syminfo.mincontract`. Look up your symbol
and write its number into [your symbol's file](../../../docker/README.md#instrument-metadata-pineforge_syminfo):

```json
{"tickerid": "BINANCE:BTCUSDT", "mincontract": 0.00001}
```

- No program of the engine reads these lists. A run goes by the lot size that you give it, or
  by the one in its [market profile](../market-profiles/README.md).
- `lot_sizes` has one size for each name, and `not_on_tradingview` the names that the exchange
  trades and TradingView doesn't list. Nothing is known here of a name that stands in neither.
- `checked` is the day on which the whole list was read.
- Other programs take their copies from here. So the path of the file and its form,
  `pineforge-lot-sizes/v1`, stay as they are, and `scripts/test_lot_sizes.py` holds the form.
