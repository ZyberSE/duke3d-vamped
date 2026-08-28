-include Makefile.user

ifeq (0,$(RELEASE))
 OPTLEVEL=-Og
else
 OPTLEVEL=-fomit-frame-pointer -O2
endif

CC?=gcc
AR?=ar
CFLAGS=-g $(OPTLEVEL) -W -Wall -Wno-unused-but-set-variable
CPPFLAGS=-Iinclude -Isrc
LDFLAGS=
o=o

SOURCES=src/drivers.c \
        src/fx_man.c \
        src/cd.c \
        src/multivoc.c \
        src/mix.c \
        src/mixst.c \
        src/pitch.c \
        src/vorbis.c \
        src/music.c \
        src/midi.c \
        src/driver_nosound.c \
        src/asssys.c

include Makefile.shared

ifeq (1,$(JFAUDIOLIB_HAVE_PAULA))
 CPPFLAGS+= -DHAVE_PAULA
 SOURCES+= src/driver_paula.c
endif

OBJECTS=$(SOURCES:%.c=%.o)

.PHONY: all
all: $(AUDIOLIB) test

include Makefile.deps

$(AUDIOLIB): $(OBJECTS)
	$(AR) cr $@ $^

$(OBJECTS): %.o: %.c
	$(CC) -c $(CPPFLAGS) $(CFLAGS) $< -o $@

test: src/test.o $(AUDIOLIB);
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(JFAUDIOLIB_LDFLAGS) -lm

.PHONY: clean
clean:
	-rm -f $(OBJECTS) $(AUDIOLIB)
