/*
 * a2n20v2_coproc_stub_ifs.sv — minimal stub interfaces for the A2-4182
 * Verilator lint + stub-interface simulation check of
 * a2n20v2_coproc_shim.sv.  Mirrors only the upstream a2bus_if / slot_if
 * members read by the shim (upstream interfaces are never modified).
 *
 * NON-DEPLOYABLE-PROBE (host simulation/lint stub only; never synthesized).
 */
`default_nettype none

interface a2bus_if;
    logic        system_reset_n;
    logic        phi0;
    logic        phi0_posedge;
    logic        phi0_negedge;
    logic        rw_n;
    logic [15:0] addr;
    logic [7:0]  data;
    modport slave (
        input system_reset_n, phi0, phi0_posedge, phi0_negedge,
        input rw_n, addr, data
    );
endinterface

interface slot_if;
    logic [2:0] slot;
    logic [7:0] card_id;
    logic       config_select_n;
    logic       dev_select_n;
    modport card (
        input slot, card_id, config_select_n, dev_select_n
    );
endinterface

`default_nettype wire
