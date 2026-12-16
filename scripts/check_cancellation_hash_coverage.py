#!/usr/bin/env python3
"""Check that the order link still folds each order's cancellation receipt."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
link = (ROOT / "src/source/order_link.cpp").read_text()
projection = (ROOT / "src/source/pine_adapter.cpp").read_text()

for value in ("receipt<PineCancellationReceipt>(order)", "detail::hash_cancellation(f, *receipt)"):
    if value not in link:
        raise SystemExit("order receipt hash coverage missing: " + value)
if "int PendingIntentView::copy_v1(" not in projection:
    raise SystemExit("intent-view C projection is missing")
print("adapter cancellation receipt and projection coverage: OK")
