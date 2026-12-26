TARGET = pspClient
OBJS = main.o

INCDIR = $(PSPDEV)/psp/include
CFLAGS = -O1 -G0 -Wall
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS = $(CFLAGS)

LIBDIR = $(PSPDEV)/psp/lib
LDFLAGS =

# Link mbedTLS for direct TLS 1.2 WebSocket & HTTPS Discord API + PSP GU/OSK/Net
LIBS = -lmbedtls -lmbedx509 -lmbedcrypto \
       -lpspgu -lpspwlan -lpspnet -lpspnet_inet -lpspnet_apctl -lpspnet_resolver \
       -lpsputility -lpspdisplay -lpspge -lpspctrl -lpsprtc -lm

EXTRA_TARGETS = EBOOT.PBP
PSP_EBOOT_TITLE = pspClient Discord

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak
