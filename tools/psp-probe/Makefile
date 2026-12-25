TARGET = anypsp_probe
OBJS = main.o

BUILD_PRX = 1
PRX_EXPORTS = exports.exp
USE_PSPSDK_LIBC = 1

CFLAGS = -O2 -G0 -Wall
ASFLAGS = $(CFLAGS)
LIBS = -lpsprtc -lpsppower -lpspdisplay -lpspctrl

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build_prx.mak
