# Host tests for flipcop/fcproto.c (pure C, no Flipper SDK)
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined
SRC := ../../flipcop/fcproto.c test_fcproto.c

test: test_fcproto
	./test_fcproto

test_fcproto: $(SRC) ../../flipcop/fcproto.h
	$(CC) $(CFLAGS) -I../../flipcop -o $@ $(SRC)

clean:
	rm -f test_fcproto

.PHONY: test clean
