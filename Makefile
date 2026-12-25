TARGET = pspClient
OBJS = main.o qrcodegen.o

INCDIR = $(PSPDEV)/psp/include
CFLAGS = -O2 -G0 -Wall
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS = $(CFLAGS)

LIBDIR = $(PSPDEV)/psp/lib
LDFLAGS =

# Standard real-hardware PSP networking, GU/display, and system utility libs
LIBS = -lpspgu -lpspnet -lpspnet_inet -lpspnet_apctl -lpspnet_resolver \
       -lpsputility -lpspdisplay -lpspge -lpspctrl -lpsprtc -lm

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = pspClient Discord

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
