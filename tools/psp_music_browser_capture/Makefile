TARGET = music_capture
OBJS = main.o imports.o
USE_KERNEL_LIBC = 1
USE_KERNEL_LIBS = 1
CFLAGS = -Os -G0 -Wall -Wextra
ASFLAGS = $(CFLAGS)
BUILD_PRX = 1
PRX_EXPORTS = exports.exp
PSP_FW_VERSION = 600
PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
