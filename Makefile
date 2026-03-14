CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c99
LDFLAGS = -lm
TARGET  = sysbit
SRC     = sysbit.c
PREFIX  = /usr/local
BINDIR  = $(PREFIX)/bin

.PHONY: all clean install uninstall test

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

install: $(TARGET)
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)
	@echo "Installed to $(DESTDIR)$(BINDIR)/$(TARGET)"

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)

test: $(TARGET)
	@echo "── Running tests ──────────────────────"
	@./$(TARGET) --version
	@./$(TARGET) --help > /dev/null && echo "  --help: OK"
	@./$(TARGET) > /dev/null && echo "  full table: OK"
	@./$(TARGET) -c > /dev/null && echo "  compact: OK"
	@./$(TARGET) -j > /dev/null && echo "  json: OK"
	@./$(TARGET) -j | python3 -c "import json,sys; d=json.load(sys.stdin); assert 'cpu' in d" && echo "  json valid: OK"
	@echo "── Tests passed ───────────────────────"

clean:
	rm -f $(TARGET) *.o
