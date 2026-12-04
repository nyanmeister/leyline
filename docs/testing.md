# Testing and measuring

The Qt suites, the native keyboard runner and the soak are described under
"Build, run, install" in [qt/README.md](../qt/README.md). This page covers the
engine.

## The suites

```sh
cargo test --locked
```

The parser round-trip test generates 10,000 structured Markdown inputs per run,
prints its seed and checks that every successful parse covers the source bytes
exactly. Replay a failure with:

```sh
LEYLINE_FUZZ_SEED=<seed> cargo test --locked --test parser_roundtrip -- --nocapture
```

`tests/name_migration.rs` moves a fake home directory through the old-name
migration and refuses to run it while a `leyline` or `leyline-qt` process is
alive, exactly as the real script does. With an editor open, that test fails;
close the editor or read the failure as that.

## Ignored tests

`cargo test` leaves out the tests marked `#[ignore]`. They are the ones at a
boundary: the external-writer freeze probes, a scaling measurement of a bulk
outside rewrite, and a 20 Hz writer storm with an intermittent flush timeout.
Run the one a change touches, with `-- --ignored --nocapture`.

The freeze probes copy a real graph and work on the copy. Name it with
`LEYLINE_FREEZE_FIXTURE=/path/to/a/graph/copy`; without that they look for
`/tmp/leyline-freeze/pristine` and skip themselves, with a note, when it is not
there. Any Logseq graph with some large pages will do. The scaling measurement
additionally expects a big `pages/Monsters.md` in it.

## Benchmarks

```sh
cargo run --locked --release --example undo_latency -- typing 12
cargo run --locked --release --example undo_latency -- paste 4096
```

measure undo and redo of a grouped typing burst, or of one pasted edit, on a
synthetic large page held in memory. Both check that the source is restored
completely. No graph file is touched.

```sh
cargo build --locked --release --example edit_latency
target/release/examples/edit_latency GRAPH PAGE DB [BLOCK_ORDINAL]
```

times opening, editing, the durable save, the acknowledged refresh, undo and
reopening of one block, then asserts that undo restored the exact source bytes.
It writes to the graph and to the database it is given, so it runs only on a
graph that contains a `.leyline-benchmark` marker file: make a disposable copy
and put the marker in it. Compare runs on fresh copies with identical bytes,
and keep the save, refresh and poll timings apart.

`leyline-qt --bench pages/A.md,pages/B.md` times page opens in the shell: one
first visit and five warm visits per page, to the painted outline.

`tools/leyline-dbgrowth` surveys how the recovery database grows over time;
see [its README](../tools/README-dbgrowth.md).
