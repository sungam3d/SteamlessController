CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wno-missing-field-initializers
steamless-xpad: steamless-xpad.c
	$(CC) $(CFLAGS) -o $@ $<
test: test.c steamless-xpad.c
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover -o unit-test test.c && ./unit-test
live-test: live-test.c
	$(CC) $(CFLAGS) -o $@ $<
clean:
	rm -f steamless-xpad unit-test live-test
.PHONY: test clean
