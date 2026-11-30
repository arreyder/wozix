# Tests

| layer | command | needs | where the tests live |
|---|---|---|---|
| unit (Go) | `go test ./...` / `make test-go` | Go; tnfsd for the TNFS tests; ROMs+Docker+disks for the MCP stdio e2e (skipped otherwise) | `internal/*/*_test.go`, `cmd/apple2-mcp/e2e_test.go` |
| simulator | `make test-sim` | toolchains only (no ROMs) | `cmd/a2test` `sim`: sim65 + mos-sim vs. the gcc host oracle |
| emulator | `make emulator-test` | ROMs (`make roms`), Docker image | `cmd/a2test` `emu`: one case per image (`emuCases`) |
| TNFS | `make tnfs-test` | tnfsd | `scripts/tnfs.sh test` + `a2test tnfs-check` |
| hardware | `make hardware-test` | the physical IIe | not implemented (exits 2) |

Every runner writes JSON to `build/reports/` (`sim.json`, `emulator.json`,
`doctor.json`); `make bench-report` renders `build/reports/bench.md`.
Exit codes: 0 pass, 1 fail, 3 blocked (prerequisite missing). A blocked
case is reported, never counted as a pass.

Rule: a new hardware claim gets a test at the lowest layer that can show it
failing (simulator < emulator < hardware), and the comment says which layer
and which emulator version verified it.
