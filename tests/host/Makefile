# Host unit tests for mb_core (no Pico SDK needed): make -C tests/host
CC ?= cc
ROOT := ../..
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter
ifeq ($(A2PICO_PHASOR),1)
CFLAGS += -DA2PICO_PHASOR=1
endif
SRC := test_mb_core.c stubs.c $(ROOT)/mb_core/src/mb_core.c $(ROOT)/mb_core/src/via6522.c \
       $(ROOT)/mb_core/src/ssi263.c $(ROOT)/mb_core/src/ssi263_synth.c $(ROOT)/mb_core/src/ayumi.c

test: test_mb_core
	./test_mb_core

test_mb_core: $(SRC) $(wildcard $(ROOT)/mb_core/include/*.h)
	$(CC) $(CFLAGS) -I$(ROOT)/mb_core/include -I$(ROOT)/mb_core/src -o $@ $(SRC) -lm

clean:
	rm -f test_mb_core

.PHONY: test clean
