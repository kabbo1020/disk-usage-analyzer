CC ?= cc
CFLAGS ?= -std=c17 -Wall -Wextra -O2

TARGET := disk-usage-analyzer
SRC := src/main.c

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $(SRC)

test: $(TARGET)
	sh tests/run_tests.sh

clean:
	rm -f $(TARGET)
