# AdityaHallucinates

A C++20 UCI chess engine. The current strength architecture is a **feature-dense micro-NNUE**: a small integer neural evaluator embedded directly in the binary, paired with the existing alpha-beta search rather than replacing it with a slower large-network stack.

## The honest 5000+ note

5000+ Elo is not claimed here. Stockfish's `UCI_Elo` calibration only reaches 3190, unrestricted top engines are far below 5000 on human-calibrated scales, and this repository has no opponent or rating pool that can validate a 5000+ claim. Inventing that number would be a hallucination, not a measurement.

What this patch does instead is measurable: it replaces the default classical evaluation with a compact neural architecture and validates it in direct A/B games.

## Architecture

### Search

- Iterative-deepening principal variation search with alpha-beta and null-window searches
- Transposition table with aging, clustered replacement, and PV-move ordering
- Late-move reductions, futility pruning, reverse-futility pruning, razoring, and late-move pruning
- Static-exchange evaluation for move ordering and quiescence pruning
- Check extensions, capture extensions, and singular extensions
- Killer, history, continuation-history, and capture-history ordering
- Lazy SMP helper threads with shared counters and shared TT
- Time control with allocation, soft/hard deadlines, and node-based time shaping

### Feature-dense micro-NNUE evaluation

The default evaluator is `EvalMode=micro`:

- 934 sparse input features per king-relative perspective
- Piece-square features, piece-mobility buckets, passed/isolated/doubled pawns, open and semi-open rook files, bishop-pair presence, king-attack units, and pawn-shelter deltas
- Two STM-relative 64-channel hidden accumulators
- Eight output buckets selected by non-pawn material
- int8/int16 inference implemented with AVX2 widening accumulation and paired integer dot products
- A lock-free direct-mapped evaluation cache keyed by the position hash
- Network weights embedded in the binary; no runtime network download is required

The network and feature map are based on Sable's MIT-licensed distilled evaluation network; attribution is in `licenses/SABLE_LICENSE`. The C++ implementation here is independent and purpose-built for this engine.

Evaluation modes can be selected through UCI:

```text
setoption name EvalMode value micro       # default, strongest measured mode
setoption name EvalMode value classical   # previous handcrafted evaluator
setoption name EvalMode value microblend  # 70/30 micro/classical by default
```

For batch experiments, `ADITYA_EVAL=classical|micro|microblend` selects the initial mode and `ADITYA_MICRO_WEIGHT=0..100` tunes the blend percentage.

## Measured validation

Small-sample results on this machine (8 CPU threads total, one thread per engine unless noted):

| Test | Result |
|---|---:|
| Micro vs classical, fixed depth 8, 16 games | 59.4% for micro |
| Micro vs classical, 0.1s/move, 24 games | 62.5% for micro |
| Micro vs classical, 0.5s/move, 16 games | 68.8% for micro |
| Classical vs Stockfish `UCI_Elo=3000`, 0.5s/move, 16 games | 15.6% |
| Micro vs Stockfish `UCI_Elo=3000`, 0.5s/move, 16 games | 31.3% |

The Stockfish comparison is intentionally same-time-control and same-machine. It supports micro being stronger than the previous default under these conditions, but 16-game matches remain noisy. It does **not** establish an absolute Elo near 5000.

Detailed validation notes are in `results/micro_nnue_validation.json`.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Python benchmark scripts need `python-chess`:

```bash
pip install python-chess
```

## Run

```bash
printf 'uci\nposition startpos\ngo depth 12\nquit\n' | ./build/aditya
```

Useful UCI options:

```text
setoption name Threads value 2
setoption name Hash value 256
setoption name EvalMode value micro
```

## Benchmark

Fetch Stockfish once:

```bash
./scripts/fetch_stockfish.sh
```

Run the strength harness:

```bash
python3 scripts/match_stockfish.py --target 3000 --games 32 --movetime 5 --threads 2
```

The summary JSON and PGNs are written under `results/`.

## TraceRoot observability

The benchmark and evaluation self-play scripts include optional TraceRoot tracing for match-level and per-game spans. Tracing is dependency-free and becomes a no-op unless the modern SDK and credentials are installed.

Requirements:

- Python 3.11 or newer for the modern TraceRoot SDK
- `TRACEROOT_API_KEY` set in the environment
- Optional `TRACEROOT_HOST_URL` for a non-default endpoint

Install:

```bash
pip install -r requirements-traceroot.txt
```

Run with tracing enabled:

```bash
TRACEROOT_API_KEY=... python3 scripts/match_stockfish.py --target 3000 --games 16 --movetime 1
TRACEROOT_API_KEY=... python3 scripts/selfplay_nnue.py --games 8 --movetime 0.1
```

Captured spans include match inputs, score summaries, per-game results, termination reasons, and ply counts. Raw move lists and large payloads are deliberately not captured. `TRACEROOT_ENABLED=0` disables export even when credentials exist.

## Legacy NNUE work

The earlier experimental HalfKA/AHNNUE evaluator remains available through `ADITYA_USE_NNUE=1` and `EvalFile`, but it is not the default because previous checkpoints were weaker than classical evaluation. See `PLAN.md` and `next.md` for the historical ladder.
