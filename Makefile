CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -s -static
TARGET ?= build/ts-keeper

all: $(TARGET)

$(TARGET): src/ts_keeper.c
	@mkdir -p $(dir $(TARGET))
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -rf build dist
