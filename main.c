#include <pspkernel.h>
#include <pspdebug.h>
#include <pspsdk.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psputility.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "qrcodegen.h"

PSP_MODULE_INFO("PSPDiscord", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define SERVER_IP "192.168.43.1"
#define TCP_PORT 8888
#define WEB_PORT 8080

int exit_callback(int arg1, int arg2, void *common) {
    sceKernelExitGame();
    return 0;
}

int CallbackThread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

void draw_qr_ascii(const uint8_t qrcode[]) {
    int size = qrcodegen_getSize(qrcode);
    for (int y = 0; y < size; y += 2) {
        pspDebugScreenPrintf("   ");
        for (int x = 0; x < size; x++) {
            bool top = qrcodegen_getModule(qrcode, x, y);
            bool bot = (y + 1 < size) ? qrcodegen_getModule(qrcode, x, y + 1) : false;
            if (top && bot) pspDebugScreenPrintf("#");
            else if (top)   pspDebugScreenPrintf("^");
            else if (bot)   pspDebugScreenPrintf(".");
            else            pspDebugScreenPrintf(" ");
        }
        pspDebugScreenPrintf("\n");
    }
}

int main(void) {
    pspDebugScreenInit();
    int thid = sceKernelCreateThread("update_thread", CallbackThread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);

    sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
    sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024);
    sceNetInetInit();
    sceNetApctlInit(0x8000, 48);

    pspDebugScreenPrintf("Connecting to Wi-Fi...\n");
    sceNetApctlConnect(1);

    int state = 0;
    while (state != PSP_NET_APCTL_STATE_GOT_IP) {
        sceNetApctlGetState(&state);
        sceKernelDelayThread(500 * 1000);
    }

    srand(time(NULL));
    int pair_code = 1000 + (rand() % 9000);

    char url[128];
    snprintf(url, sizeof(url), "http://%s:%d/pair?code=%d", SERVER_IP, WEB_PORT, pair_code);

    uint8_t qrcode[qrcodegen_BUFFER_LEN_MAX];
    uint8_t tempBuffer[qrcodegen_BUFFER_LEN_MAX];
    qrcodegen_encodeText(url, tempBuffer, qrcode, qrcodegen_Ecc_LOW,
                         qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                         qrcodegen_Mask_AUTO, true);

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(TCP_PORT);
    inet_pton(AF_INET, SERVER_IP, &addr.sin_addr);

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        pspDebugScreenPrintf("Bridge offline! Start node bridge.js in Termux.\n");
        while (1) sceKernelDelayThread(100000);
    }

    char reg_msg[32];
    snprintf(reg_msg, sizeof(reg_msg), "PAIR:%d\n", pair_code);
    send(sock, reg_msg, strlen(reg_msg), 0);

    pspDebugScreenClear();
    pspDebugScreenPrintf("Scan QR on Android to connect PSP Discord:\n\n");
    draw_qr_ascii(qrcode);
    pspDebugScreenPrintf("\nURL: %s\nWaiting for scan...\n", url);

    char buf[512];
    bool paired = false;
    while (1) {
        int len = recv(sock, buf, sizeof(buf) - 1, 0);
        if (len > 0) {
            buf[len] = '\0';
            if (!paired && strstr(buf, "PAIRED_OK") != NULL) {
                paired = true;
                pspDebugScreenClear();
                pspDebugScreenPrintf("QR Scanned! Connected to Discord:\n----------------------------------\n");
                continue;
            }
            if (paired) {
                pspDebugScreenPrintf("%s", buf);
            }
        }
        sceKernelDelayThread(50 * 1000);
    }
    return 0;
}
