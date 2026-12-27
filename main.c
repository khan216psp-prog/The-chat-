#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psputility.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

PSP_MODULE_INFO("pspClient", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define printf pspDebugScreenPrintf
#define BRIDGE_HOST "192.168.1.9"
#define BRIDGE_PORT 8080

static int exit_request = 0;

int exit_callback(int arg1, int arg2, void *common) {
    exit_request = 1;
    return 0;
}

int callback_thread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

int setup_callbacks(void) {
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
    return thid;
}

int init_network(void) {
    sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    sceUtilityLoadNetModule(PSP_NET_MODULE_INET);

    if (sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024) < 0) return -1;
    if (sceNetInetInit() < 0) return -2;
    if (sceNetApctlInit(0x8000, 48) < 0) return -3;

    // Connect using first saved Wi-Fi profile (index 1)
    if (sceNetApctlConnect(1) < 0) return -4;

    int state = 0;
    while (!exit_request) {
        sceNetApctlGetState(&state);
        if (state == PSP_NET_APCTL_STATE_GOT_IP) return 0;
        sceKernelDelayThread(200 * 1000);
    }
    return -5;
}

int http_request(const char *method, const char *path, const char *body, char *out_buf, int out_size) {
    int sock = sceNetInetSocket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return -1;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BRIDGE_PORT);
    sceNetInetInetAton(BRIDGE_HOST, &addr.sin_addr);

    if (sceNetInetConnect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        sceNetInetClose(sock);
        return -2;
    }

    char req[2048];
    int body_len = body ? (int)strlen(body) : 0;
    int req_len = snprintf(
        req, sizeof(req),
        "%s %s HTTP/1.0\r\n"
        "Host: %s:%d\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n\r\n"
        "%s",
        method, path, BRIDGE_HOST, BRIDGE_PORT, body_len, body ? body : ""
    );

    sceNetInetSend(sock, req, req_len, 0);

    int total = 0, r = 0;
    while (total < out_size - 1 && (r = sceNetInetRecv(sock, out_buf + total, out_size - 1 - total, 0)) > 0) {
        total += r;
    }
    out_buf[total] = '\0';
    sceNetInetClose(sock);

    char *payload = strstr(out_buf, "\r\n\r\n");
    if (payload) {
        payload += 4;
        memmove(out_buf, payload, strlen(payload) + 1);
    }
    return total;
}

int main(void) {
    setup_callbacks();
    pspDebugScreenInit();
    printf("pspClient: Connecting to Wi-Fi...\n");

    if (init_network() < 0) {
        printf("Wi-Fi connection failed.\n");
        sceKernelDelayThread(3 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    char resp[8192];
    printf("Requesting QR URL from bridge (%s:%d)...\n", BRIDGE_HOST, BRIDGE_PORT);

    if (http_request("GET", "/qr", NULL, resp, sizeof(resp)) > 0) {
        // Pass `resp` (e.g., https://discord.com...) to your QR renderer here
        printf("Scan QR URL:\n%s\n\n", resp);
    } else {
        printf("Bridge unreachable.\n");
    }

    SceCtrlData pad;
    while (!exit_request) {
        sceCtrlReadBufferPositive(&pad, 1);

        if (pad.Buttons & PSP_CTRL_CROSS) {
            if (http_request("GET", "/messages", NULL, resp, sizeof(resp)) > 0) {
                pspDebugScreenClear();
                printf("Latest Messages:\n%s\n", resp);
            }
            sceKernelDelayThread(300 * 1000);
        }

        if (pad.Buttons & PSP_CTRL_SQUARE) {
            http_request("POST", "/send", "{\"content\":\"Hello from PSP!\"}", resp, sizeof(resp));
            printf("Sent message!\n");
            sceKernelDelayThread(300 * 1000);
        }

        sceKernelDelayThread(50 * 1000);
    }

    sceNetApctlTerm();
    sceNetInetTerm();
    sceNetTerm();
    sceKernelExitGame();
    return 0;
}
