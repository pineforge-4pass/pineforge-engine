#!/usr/bin/env python3
"""Resolve the filesystem roots used by the parity scripts, and read a corpus's market.

The installed parity bundle is flat, so its scripts cannot infer the harness
from a repository checkout.  For ``harness_dir`` the resolution order is an
explicit argument, ``PINEFORGE_PARITY_HARNESS_DIR``, then the source-checkout
``REPO_ROOT / "docker"`` default only when no ``PARITY-MANIFEST.json`` is
beside this module.  An installed bundle with no configured harness returns
``None`` so its adapter can refuse the run without guessing a sibling
directory.

A corpus names the market of its price files in ``market.json`` at its top.
The runner and the comparison both read it here.
"""
from __future__ import annotations

from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
import json
import os
from pathlib import Path


SCRIPT_ROOT = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_ROOT.parent

CORPUS_ENV = "PINEFORGE_PARITY_CORPUS_ROOT"
DERIVED_ENV = "PINEFORGE_PARITY_DERIVED_WORKSPACE"
HARNESS_ENV = "PINEFORGE_PARITY_HARNESS_DIR"

# The units that prices, profits and sizes are judged in.
UNITS = ("mintick", "point_value", "qty_step")
# A corpus holds its strategies in these folders and in special-validation/<group>/.
CORPUS_CATEGORIES = ("basic", "community", "validation", "parity-anomalies")
# The corpus's own market, at the top of the corpus: its units and the price
# files that belong to it.
MARKET_FILE = "market.json"
MARKET_SCHEMA = "pineforge-corpus-market-v1"


@dataclass(frozen=True)
class ParityPaths:
    """The three externally selected roots and their source checkout."""

    corpus_root: Path
    derived_workspace: Path
    harness_dir: Path | None
    repo_root: Path = REPO_ROOT


def _resolve(value, environment_name: str, default: Path) -> Path:
    if value is None:
        value = os.environ.get(environment_name)
    if value is None or str(value) == "":
        value = default
    return Path(value).expanduser().resolve()


def _resolve_harness_dir(value) -> Path | None:
    configured = value if value is not None else os.environ.get(HARNESS_ENV)
    if configured is not None and str(configured) != "":
        return Path(configured).expanduser().resolve()
    if (SCRIPT_ROOT / "PARITY-MANIFEST.json").is_file():
        return None
    return (REPO_ROOT / "docker" / "run_json.py").parent.resolve()


def resolve_paths(*, corpus_root=None, derived_workspace=None,
                  harness_dir=None) -> ParityPaths:
    """Resolve parity roots in explicit, environment, checkout order."""
    return ParityPaths(
        corpus_root=_resolve(
            corpus_root, CORPUS_ENV, REPO_ROOT / "corpus"),
        derived_workspace=_resolve(
            derived_workspace, DERIVED_ENV, REPO_ROOT / "corpus" / "data" / "derived"),
        harness_dir=_resolve_harness_dir(harness_dir),
    )


class UnitsError(ValueError):
    """A strategy of a corpus lacks a unit or contradicts the corpus's market."""


def positive_unit(raw) -> Decimal | None:
    """A unit as a number above zero, None for anything else."""
    if raw is None or isinstance(raw, bool):
        return None
    try:
        unit = Decimal(str(raw))
    except (InvalidOperation, ValueError):
        return None
    return unit if unit.is_finite() and unit > 0 else None


def corpus_of(strategy_dir: Path) -> Path | None:
    """The top of the corpus that holds this strategy, None for a folder elsewhere."""
    group = strategy_dir.parent
    if group.name in CORPUS_CATEGORIES:
        return group.parent
    if group.parent.name == "special-validation":
        return group.parent.parent
    return None


def corpus_market(root: Path) -> tuple[str, set[Path], dict[str, Decimal]] | None:
    """The corpus's market: its name, its price files and its units."""
    path = root / MARKET_FILE
    if not path.exists():
        return None
    try:
        with path.open(encoding="utf-8") as f:
            market = json.load(f)
        name, price_files = market["market"], market["price_files"]
        units = {unit: positive_unit(market[unit]) for unit in UNITS}
        if (market["schema_version"] != MARKET_SCHEMA or not isinstance(price_files, list)
                or None in units.values()):
            raise ValueError(f"needs schema_version {MARKET_SCHEMA}, a list of price_files "
                             f"and a number above zero for {', '.join(UNITS)}")
        return name, {(root / file).resolve() for file in price_files}, units
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise UnitsError(f"{path} is no market file: {exc!r}") from exc


__all__ = [
    "CORPUS_CATEGORIES",
    "CORPUS_ENV",
    "DERIVED_ENV",
    "HARNESS_ENV",
    "MARKET_FILE",
    "MARKET_SCHEMA",
    "ParityPaths",
    "UNITS",
    "UnitsError",
    "corpus_market",
    "corpus_of",
    "positive_unit",
    "resolve_paths",
]
