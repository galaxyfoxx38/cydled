#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <psputility.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>

PSP_MODULE_INFO("CYDLED", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER);
PSP_HEAP_SIZE_KB(-1024);

#define CYD_IP   "192.168.4.1"
#define CYD_PORT 4210
#define print    pspDebugScreenPrintf

static volatile int running = 1;

static int exitCallback(int a, int b, void *c) {
    running = 0;
    return 0;
}

static int callbackThread(SceSize args, void *argp) {
    int id = sceKernelCreateCallback("exit", exitCallback, NULL);
    sceKernelRegisterExitCallback(id);
    sceKernelSleepThreadCB();
    return 0;
}

static void setupCallbacks(void) {
    int t = sceKernelCreateThread("cb", callbackThread, 0x11, 0xFA0, 0, 0);
    if (t >= 0) sceKernelStartThread(t, 0, 0);
}

static unsigned int pressedButtons(void) {
    static unsigned int old = 0;
    SceCtrlData pad;
    sceCtrlReadBufferPositive(&pad, 1);
    unsigned int pressed = pad.Buttons & ~old;
    old = pad.Buttons;
    return pressed;
}

static int netStart(void) {
    int r;
    if ((r = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON)) < 0) return r;
    if ((r = sceUtilityLoadNetModule(PSP_NET_MODULE_INET)) < 0) return r;
    if ((r = sceNetInit(128 * 1024, 42, 4096, 42, 4096)) < 0) return r;
    if ((r = sceNetInetInit()) < 0) return r;
    if ((r = sceNetApctlInit(0x8000, 48)) < 0) return r;
    return 0;
}

/* pick one of the PSP's saved network connections */
static int pickProfile(void) {
    int ids[32];
    char names[32][128];
    int count = 0, sel = 0, i;

    for (i = 1; i < 32; i++) {
        netData data;
        if (sceUtilityCheckNetParam(i) != 0) continue;
        memset(&data, 0, sizeof(data));
        sceUtilityGetNetParam(i, PSP_NETPARAM_NAME, &data);
        ids[count] = i;
        snprintf(names[count], sizeof(names[count]), "%s", data.asString);
        count++;
    }

    pspDebugScreenClear();
    while (running) {
        pspDebugScreenSetXY(0, 0);
        print("Pick your CYD-LED connection\n");
        print("UP/DOWN = move, X = connect, START = exit\n\n");
        if (count == 0) print("No saved connections. Make one in Settings.\n");
        for (i = 0; i < count; i++)
            print("%c %-40.40s\n", i == sel ? '>' : ' ', names[i]);

        unsigned int p = pressedButtons();
        if (p & PSP_CTRL_START) return -1;
        if (count > 0) {
            if (p & PSP_CTRL_UP)    sel = (sel + count - 1) % count;
            if (p & PSP_CTRL_DOWN)  sel = (sel + 1) % count;
            if (p & PSP_CTRL_CROSS) return ids[sel];
        }
        sceDisplayWaitVblankStart();
    }
    return -1;
}

static int wifiConnect(int profile) {
    int r = sceNetApctlConnect(profile);
    if (r < 0) return r;

    pspDebugScreenClear();
    unsigned int start = sceKernelGetSystemTimeLow();
    while (running) {
        int state = 0;
        r = sceNetApctlGetState(&state);
        if (r < 0) return r;

        pspDebugScreenSetXY(0, 0);
        print("Connecting... state %d/4   \n", state);
        print("START = cancel\n");

        if (state == PSP_NET_APCTL_STATE_GOT_IP) return 0;
        if (pressedButtons() & PSP_CTRL_START) return -1;
        if (sceKernelGetSystemTimeLow() - start > 20000000) return -2;
        sceKernelDelayThread(50000);
    }
    return -1;
}

static void waitForExit(void) {
    print("\nPress START to exit.\n");
    while (running) {
        if (pressedButtons() & PSP_CTRL_START) break;
        sceDisplayWaitVblankStart();
    }
}

static int clampInt(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void controlLoop(int sock) {
    static const int presets[][3] = {
        {255,0,0}, {0,255,0}, {0,0,255}, {255,255,0},
        {0,255,255}, {255,0,255}, {255,255,255}, {255,80,0}
    };
    static const char *labels[] = { "Red", "Green", "Blue", "Brightness" };

    int val[4] = { 0, 0, 255, 30 };   /* R, G, B, brightness % */
    int on = 0, sel = 0, preset = 2, i;
    int gotReply = 0, changed = 1;
    unsigned int lastSend = 0, lastReply = 0;

    struct sockaddr_in cyd;
    memset(&cyd, 0, sizeof(cyd));
    cyd.sin_family = AF_INET;
    cyd.sin_port = htons(CYD_PORT);
    cyd.sin_addr.s_addr = inet_addr(CYD_IP);

    pspDebugScreenClear();
    while (running) {
        unsigned int p = pressedButtons();
        if (p & PSP_CTRL_START) break;

        if (p & PSP_CTRL_UP)   sel = (sel + 3) % 4;
        if (p & PSP_CTRL_DOWN) sel = (sel + 1) % 4;

        int step = 0;
        if (p & PSP_CTRL_LEFT)     step -= 5;
        if (p & PSP_CTRL_RIGHT)    step += 5;
        if (p & PSP_CTRL_LTRIGGER) step -= 25;
        if (p & PSP_CTRL_RTRIGGER) step += 25;
        if (step) {
            val[sel] = clampInt(val[sel] + step, 0, sel == 3 ? 100 : 255);
            changed = 1;
        }

        if (p & PSP_CTRL_CROSS) {
            on = !on;
            changed = 1;
        }
        if (p & PSP_CTRL_TRIANGLE) {
            preset = (preset + 1) % 8;
            for (i = 0; i < 3; i++) val[i] = presets[preset][i];
            changed = 1;
        }

        /* send on change, and every 250 ms in case a packet gets lost */
        unsigned int now = sceKernelGetSystemTimeLow();
        if ((changed && now - lastSend > 30000) || now - lastSend > 250000) {
            char msg[64];
            snprintf(msg, sizeof(msg), "LED %d %d %d %d %d",
                     val[0], val[1], val[2], val[3], on);
            sendto(sock, msg, strlen(msg), 0,
                   (struct sockaddr *)&cyd, sizeof(cyd));
            lastSend = now;
            changed = 0;
        }

        char reply[16];
        while (recv(sock, reply, sizeof(reply), MSG_DONTWAIT) > 0) {
            gotReply = 1;
            lastReply = now;
        }
        int linked = gotReply && (now - lastReply < 1500000);

        pspDebugScreenSetXY(0, 0);
        print("CYD BLINKY REMOTE\n\n");
        print("Link:   %-12s\n", linked ? "CONNECTED" : "no reply");
        print("Blinky: %-4s\n\n", on ? "ON" : "OFF");
        for (i = 0; i < 4; i++)
            print("%c %-11s %3d%c  \n", i == sel ? '>' : ' ',
                  labels[i], val[i], i == 3 ? '%' : ' ');
        print("\nX = on/off      TRIANGLE = color preset\n");
        print("UP/DOWN = pick  LEFT/RIGHT = change by 5\n");
        print("L/R = change by 25      START = exit\n");

        sceDisplayWaitVblankStart();
    }
}

int main(void) {
    setupCallbacks();
    pspDebugScreenInit();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);

    int r = netStart();
    if (r < 0) {
        print("Network init failed: 0x%08X\n", r);
        waitForExit();
        sceKernelExitGame();
    }

    int profile = pickProfile();
    if (profile >= 0) {
        r = wifiConnect(profile);
        if (r < 0) {
            print("\nConnection failed/cancelled: 0x%08X\n", r);
            waitForExit();
        } else {
            int sock = socket(AF_INET, SOCK_DGRAM, 0);
            if (sock < 0) {
                print("Socket failed\n");
                waitForExit();
            } else {
                controlLoop(sock);
                close(sock);
            }
        }
        sceNetApctlDisconnect();
    }

    sceNetApctlTerm();
    sceNetInetTerm();
    sceNetTerm();
    sceKernelExitGame();
    return 0;
}