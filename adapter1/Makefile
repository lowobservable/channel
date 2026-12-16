DTC ?= dtc
INCLUDE ?= ../../../ebaz4205_linux/deps/u-boot-xlnx/include

all: chan_out.dtbo

%.dtbo: %.dtso
	cpp -nostdinc -I $(INCLUDE) -undef -x assembler-with-cpp $< | $(DTC) -@ -O dtb -o $@ -

clean:
	rm -f *.dtbo

.PHONY: all clean
