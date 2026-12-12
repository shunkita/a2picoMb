# Apple II test programs (6502), assembled with cc65: make -C tests/hardware [SLOT=5]
SLOT ?= 5
all: mbstress.bin mbexp.bin mbtone.bin
%.bin: %.s mbtest.cfg
	cl65 -t none -C mbtest.cfg -D SLOT=$(SLOT) -o $@ $<
clean:
	rm -f *.bin *.o
.PHONY: all clean
