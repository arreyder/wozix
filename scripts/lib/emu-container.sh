#!/bin/sh
# emu-container.sh -- A2-875. Sourced by the MAME harnesses:
#
#   . "$ROOT/scripts/lib/emu-container.sh"
#   emu_container_new cname          # one per boot: emu-run.sh -n "$cname"
#   emu_container_cleanup            # from the harness's EXIT trap
#
# A harness stops only the containers it named. It used to kill every
# apple2-lab:dev container, which closed an interactive play-maux window and
# any other agent's boot. Call these from the harness's own shell, not a
# subshell: the names are recorded in a variable.
EMU_CONTAINERS=""
EMU_CONTAINER_SEQ=0
EMU_CONTAINER_RUN="$$-$(date +%s)"

# emu_container_new VAR -- sets VAR to a new name and records it.
emu_container_new() {
    EMU_CONTAINER_SEQ=$((EMU_CONTAINER_SEQ + 1))
    _ec_name="a2emu-$EMU_CONTAINER_RUN-$EMU_CONTAINER_SEQ"
    EMU_CONTAINERS="$EMU_CONTAINERS $_ec_name"
    eval "$1=\$_ec_name"
}

# Remove this run's containers, running or not. Others are never listed.
emu_container_cleanup() {
    for _ec_name in $EMU_CONTAINERS; do
        docker rm -f "$_ec_name" >/dev/null 2>&1 || true
    done
    return 0
}

# How many of this run's containers are still running.
emu_container_left() {
    _ec_n=0
    for _ec_name in $EMU_CONTAINERS; do
        if [ "$(docker inspect -f '{{.State.Running}}' "$_ec_name" 2>/dev/null)" = true ]; then
            _ec_n=$((_ec_n + 1))
        fi
    done
    echo "$_ec_n"
}
