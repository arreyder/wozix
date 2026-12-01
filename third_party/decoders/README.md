# Third-party 6502 decoders (benchmark inputs)

Vendored unmodified for the compression benchmark (`cmd/a2zbench`,
`docs/research/compression-6502.md`). `benchmarks/zbench/port.py`
generates ca65 versions under `build/` with syntax-only changes, marked
as altered in each generated header (zlib license clause 2).

| Directory | Upstream | Commit | License |
|---|---|---|---|
| `lzsa/` | https://github.com/emmanuel-marty/lzsa (`asm/6502`), Emmanuel Marty and Peter Ferrie | `15ee2dfe118eeb8f7683ca44f64821c3a61ca1e5` | zlib (`LICENSE`, `LICENSE.zlib.md`) |
| `zx02/` | https://github.com/dmsc/zx02 (`6502`), DMSC; format derived from ZX0 by Einar Saukas | `7ffa0e782c9f5718a8d77ba021c6babc78c7fe19` | MIT (`LICENSE`); ZX0 BSD-3 (`LICENSE.zx0`) |

Reviewed but not vendored: TSCrunch (https://github.com/tonysavon/TSCrunch,
commit `16f7376d04c91b71477cd2159b4dedf0f1d8995c`, Apache-2.0). Its
decoder is KickAssembler source; the benchmark measures its compression
ratio with the C encoder only.

`firmware/zcodec/zx02b.s` is a derived, bounded decoder based on
`zx02/zx02-optim.asm` (MIT notice kept in the file).
