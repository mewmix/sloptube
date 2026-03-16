CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra -Werror -std=c11
LDFLAGS ?= -lsqlite3

BIN := bin/sloptube
SRC := src/main.c

.PHONY: all dev run clean db checkpoint

all: $(BIN)

$(BIN): $(SRC)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(SRC) -o $(BIN) $(LDFLAGS)

dev: all db
	./$(BIN)

run: all
	./$(BIN)

db:
	@mkdir -p tmp
	sqlite3 tmp/sloptube.db < sql/schema.sql

checkpoint:
	./scripts/checkpoint.sh

clean:
	rm -rf bin/*.o $(BIN)
