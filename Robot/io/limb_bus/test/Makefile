# Host simulation of the limb-bus firmware-update protocol (see the header of
# limb_bus_sim_test.c). `make test` builds and runs it; exit status 0 = pass.
CC ?= cc
CFLAGS := -std=gnu11 -Wall -Wextra -g -Istub -I../../../../TimbreOS -I..
OUT := /tmp/limb_bus_sim

test: $(OUT)
	$(OUT)

$(OUT): limb_bus_sim_test.c sim_ctl_tu.c sim_node_tu.c ren_ctl.h ren_node.h \
        ../limb_bus.c ../limb_bus_node.c ../limb_bus_update_receiver.c ../limb_bus_update_sender.c ../*.h
	$(CC) $(CFLAGS) limb_bus_sim_test.c sim_ctl_tu.c sim_node_tu.c -o $@

.PHONY: test
