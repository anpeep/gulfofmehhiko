# SPDX-License-Identifier: MIT

CFLAGS?= -Wall -Wextra  # do we have?
# Because these targets don’t produce any outputs of the same name they are ‘phony’
.PHONY: all clean  #  targets aint real file names
all: watch

watch: watch.o runcmd.o  # link us plz

watch.o: watch.c runcmd.h  # if u edit 1 of us, edit other too
runcmd.o: runcmd.c runcmd.h

clean:
	rm -f *.o watch
