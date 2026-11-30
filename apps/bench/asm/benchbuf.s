; Page-aligned benchmark buffers for cc65 builds (cc65 C has no alignment
; attribute). LLVM-MOS and the host build align them in kernels.c. With
; equal alignment on every target, indexed accesses cross pages identically
; (docs/profiling.md section 6, backlog E10).
        .export _bench_src, _bench_dst
BENCH_BUF_LEN = 1024

        .segment "BSS"
        .align 256
_bench_src: .res BENCH_BUF_LEN
_bench_dst: .res BENCH_BUF_LEN
