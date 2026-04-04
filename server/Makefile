# LMS C server — requires PostgreSQL libpq dev headers/libs.
# Linux (Debian/Ubuntu): sudo apt install libpq-dev postgresql-client
# Set PGPREFIX if libpq is not in default paths, e.g.:
#   make PGPREFIX=/usr/pgsql-16
#
# Windows (MinGW-w64): install PostgreSQL, then e.g.
#   make PGPREFIX="C:/Program Files/PostgreSQL/16"

PGPREFIX ?=
ifneq ($(PGPREFIX),)
  PG_INC := -I$(PGPREFIX)/include
  PG_LIB := -L$(PGPREFIX)/lib
endif

CC       := gcc
CFLAGS   := -Wall -Wextra -O2 $(PG_INC)
LDFLAGS  := $(PG_LIB) -lpq -lpthread
# Windows MinGW also needs: -lws2_32 (auto if linking with winsock usage — add for safety)
ifeq ($(OS),Windows_NT)
  LDFLAGS += -lws2_32
endif

OBJS := json_utils.o db.o handlers.o server.o

.PHONY: all clean single

all: lms_server

# Один файл — без pthread (обработка клиентов по очереди)
single: lms_server_single

lms_server_single: lms_server_single.c
	$(CC) $(CFLAGS) -o $@ $< $(PG_LIB) -lpq $(if $(filter Windows_NT,$(OS)),-lws2_32,)

lms_server: $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c db.h handlers.h json_utils.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) lms_server lms_server.exe lms_server_single lms_server_single.exe
