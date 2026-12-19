IVERILOG ?= iverilog
VERILATOR ?= verilator

TESTS ?= $(basename $(wildcard *_tb.v))
RTL = ../rtl
MACROS = assert.v

all: lint tests

lint: *_tb.v
	@echo "Linting tests disabled due to syntax incompatible with Verilator"
	#for file in $^; do \
	#	$(VERILATOR) -lint-only -Wall -Wno-PINCONNECTEMPTY -Wno-PINMISSING --timing --quiet -y $(RTL) $$file; \
	#done

tests: $(addsuffix .vvp,$(TESTS))
	./run_tests.sh $^

channel_out_protocol_tb.vvp: channel_out_protocol_tb.v $(RTL)/channel_out_protocol.v $(RTL)/mock_cu.v $(RTL)/tee.v axis_source_bfm.v axis_sink_bfm.v $(MACROS)
device_scheduler_tb.vvp: device_scheduler_tb.v $(RTL)/device_scheduler.v $(RTL)/device_arbiter.v axis_source_bfm.v axis_sink_bfm.v $(MACROS)
axi_mm_channel_out_tb.vvp: axi_mm_channel_out_tb.v $(RTL)/axi_mm_channel_out.v $(RTL)/channel_out_protocol.v $(RTL)/axi_byte_io.v $(RTL)/axi_byte_addresser.v $(RTL)/device_table.v $(RTL)/device_scheduler.v $(RTL)/device_arbiter.v $(RTL)/mock_cu.v $(RTL)/tee.v axil_master_bfm.v axil_slave_bfm.v $(MACROS)

%_tb.vvp:
	$(IVERILOG) -o $@ $^

clean:
	rm -f *.vvp *.vcd

.PHONY: all lint tests clean
