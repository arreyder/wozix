# A2-1869 fixed-memory C99 predictor/validator (HOST / MODEL only).
CC ?= gcc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Werror
LDLIBS ?= -lm
B := build

all: $(B)/wpu_predictor $(B)/test_wpu_predictor

$(B):
	mkdir -p $(B)

$(B)/wpu_predictor: wpu_predictor.c wpu_predictor_main.c wpu_predictor.h | $(B)
	$(CC) $(CFLAGS) -o $@ wpu_predictor.c wpu_predictor_main.c $(LDLIBS)

$(B)/test_wpu_predictor: wpu_predictor.c test_wpu_predictor.c wpu_predictor.h | $(B)
	$(CC) $(CFLAGS) -o $@ wpu_predictor.c test_wpu_predictor.c $(LDLIBS)

test: $(B)/test_wpu_predictor
	$(B)/test_wpu_predictor

clean:
	rm -rf $(B)

.PHONY: all test clean
