CC ?= cc
CFLAGS ?= -O3 -ffast-math -std=c11 -Wall -Wextra
SDL_CFLAGS := $(shell sdl2-config --cflags)
SDL_LIBS := $(shell sdl2-config --libs)

game-c: game.c patterns.inc
	$(CC) $(CFLAGS) $(SDL_CFLAGS) game.c -o game-c $(SDL_LIBS)

clean:
	rm -f game-c playtest

.PHONY: clean

playtest: game.c patterns.inc playtest.c
	$(CC) $(CFLAGS) $(SDL_CFLAGS) playtest.c -o playtest $(SDL_LIBS)

test: playtest
	./playtest

.PHONY: test
