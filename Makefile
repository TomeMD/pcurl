CC = gcc
CFLAGS = -Wall -Wextra -O3 -D_GNU_SOURCE
LDFLAGS = -lcurl -lpthread

SRC_DIR = src
BIN_DIR = bin

TARGET = $(BIN_DIR)/pcurl
SRC = $(SRC_DIR)/pcurl.c

all: $(TARGET)

$(TARGET): $(SRC)
	@mkdir -p $(BIN_DIR)
	$(CC) $(CFLAGS) $< -o $@ $(LDFLAGS)

install: $(TARGET)
	install -m 755 $(TARGET) /usr/local/bin/pcurl

uninstall:
	rm -f /usr/local/bin/pcurl

clean:
	rm -rf $(BIN_DIR)

.PHONY: all install uninstall clean