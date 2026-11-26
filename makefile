
TARGET = cydled
OBJS = main.o

CFLAGS = -O2 -G0 -Wall
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS = $(CFLAGS)

BUILD_PRX = 1
LIBS = -lpspnet -lpspnet_inet -lpspnet_apctl -lpsputility

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = CYD Blinky Remote

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak