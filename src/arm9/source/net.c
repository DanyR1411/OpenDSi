// OpenDSi Wi-Fi debug link. Clean-room code.
//
// The DSi dials the Mac (host.cfg). The Mac tool sends one command per line.
// Commands: PING, LS, GET, PUT, RM, RUN, CRASH, SCREEN, REBOOT, BYE.
#include <nds.h>
#include <dswifi9.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <arpa/inet.h>

#include <dirent.h>
#include <stdarg.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../common/odsi_shared.h"
#include "crash.h"
#include "net.h"
#include "telemetry.h"

#define HOST_CFG ODSI_DIR "/host.cfg"
#define WIFI_CFG ODSI_DIR "/wifi.cfg"
#define RETRY_MS 3000

typedef enum {
    NS_OFF, NS_INIT, NS_SCAN, NS_RETRY, NS_ASSOC, NS_CONNECT, NS_LINKED, NS_FAILED
} net_state_t;

static net_state_t st = NS_OFF;
static char cfg_host[64] = "";
static int cfg_port = 7777;
static char cfg_ssid[33] = "";
static char cfg_pass[65] = "";
static int sock = -1;
static uint32_t next_try_ms;
static uint32_t scan_start_ms;
static int scan_fails;
static char rxbuf[600];
static int rxlen;
static char status_text[64] = "off";
static net_run_cb_t run_cb;

const char *net_status(void) { return status_text; }

static void set_status(const char *s)
{
    snprintf(status_text, sizeof(status_text), "%s", s);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = 0;
}

static void load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "host")) snprintf(cfg_host, sizeof(cfg_host), "%s", v);
        else if (!strcmp(k, "port")) cfg_port = atoi(v);
        else if (!strcmp(k, "ssid")) snprintf(cfg_ssid, sizeof(cfg_ssid), "%s", v);
        else if (!strcmp(k, "pass")) snprintf(cfg_pass, sizeof(cfg_pass), "%s", v);
    }
    fclose(f);
}

// host.cfg: host=, port=   wifi.cfg: ssid=, pass= (empty ssid = DSi saved settings)
static bool load_cfg(void)
{
    load_file(HOST_CFG);
    load_file(WIFI_CFG);
    return cfg_host[0] != 0;
}

// ---------------------------------------------------------------- I/O --

static bool send_all(const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        int n = send(sock, p, len, 0);
        if (n <= 0)
            return false;
        p += n;
        len -= n;
    }
    return true;
}

static void sendf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sendf(const char *fmt, ...)
{
    if (sock < 0)
        return;
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b) - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(b) - 2)
        n = sizeof(b) - 2;
    b[n++] = '\n';
    send_all(b, n);
}

static void mirror_line(const char *line)
{
    if (st == NS_LINKED)
        sendf("%s", line);
}

static bool recv_exact(void *dst, size_t len)
{
    uint8_t *p = dst;
    // Use bytes that are already in the line buffer first.
    if (rxlen > 0) {
        size_t take = (size_t)rxlen < len ? (size_t)rxlen : len;
        memcpy(p, rxbuf, take);
        memmove(rxbuf, rxbuf + take, rxlen - take);
        rxlen -= take;
        p += take;
        len -= take;
    }
    while (len) {
        int n = recv(sock, p, len, 0);
        if (n <= 0)
            return false;
        p += n;
        len -= n;
    }
    return true;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

// ----------------------------------------------------------- commands --

static void cmd_ls(const char *path)
{
    DIR *d = opendir(path);
    if (!d) {
        sendf("ERR opendir errno=%d", errno);
        return;
    }
    struct dirent *e;
    char full[300];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat s;
        if (stat(full, &s) == 0 && S_ISDIR(s.st_mode))
            sendf("D %s", e->d_name);
        else
            sendf("F %s %ld", e->d_name, (long)(stat(full, &s) == 0 ? s.st_size : -1));
    }
    closedir(d);
    sendf("END");
}

static void cmd_get(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        sendf("ERR open errno=%d", errno);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    sendf("DATA %ld", size);
    crash_wd_pause = true;
    static uint8_t buf[16384];
    long left = size;
    while (left > 0) {
        size_t n = fread(buf, 1, left < (long)sizeof(buf) ? (size_t)left : sizeof(buf), f);
        if (n == 0)
            break;
        if (!send_all(buf, n))
            break;
        left -= n;
    }
    fclose(f);
    crash_wd_pause = false;
}

static void cmd_put(char *args)
{
    char *sp = strrchr(args, ' ');
    if (!sp) {
        sendf("ERR usage PUT <path> <size>");
        return;
    }
    *sp = 0;
    long size = atol(sp + 1);
    const char *path = args;
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        sendf("ERR open errno=%d", errno);
        return;
    }
    sendf("READY");
    crash_wd_pause = true;
    static uint8_t buf[16384];
    long left = size;
    uint32_t crc = 0;
    uint32_t t0 = tm_ms();
    bool ok = true;
    while (left > 0) {
        size_t want = left < (long)sizeof(buf) ? (size_t)left : sizeof(buf);
        if (!recv_exact(buf, want)) { ok = false; break; }
        crc = crc32_update(crc, buf, want);
        if (fwrite(buf, 1, want, f) != want) { ok = false; break; }
        left -= want;
    }
    fclose(f);
    crash_wd_pause = false;
    if (!ok) {
        remove(tmp);
        sendf("ERR transfer");
        return;
    }
    remove(path);
    rename(tmp, path);
    uint32_t ms = tm_ms() - t0;
    sendf("OK crc=%08lx ms=%lu", (unsigned long)crc, (unsigned long)ms);
    BOOTLOG("NET_PUT", "path=%s size=%ld crc=%08lx ms=%lu", path, size,
            (unsigned long)crc, (unsigned long)ms);
}

static void handle_line(char *line)
{
    trim(line);
    char *arg = strchr(line, ' ');
    if (arg)
        *arg++ = 0;
    else
        arg = "";

    if (!strcmp(line, "PING")) {
        sendf("PONG ms=%lu beat=%lu", (unsigned long)tm_ms(), (unsigned long)crash_main_beat);
    } else if (!strcmp(line, "LS")) {
        cmd_ls(arg[0] ? arg : "/");
    } else if (!strcmp(line, "GET")) {
        cmd_get(arg);
    } else if (!strcmp(line, "PUT")) {
        cmd_put(arg);
    } else if (!strcmp(line, "RM")) {
        sendf(remove(arg) == 0 ? "OK" : "ERR remove");
    } else if (!strcmp(line, "MKDIR")) {
        mkdir(arg, 0777);
        sendf("OK");
    } else if (!strcmp(line, "SCREEN")) {
        tm_capture_screen_state("net_request");
        sendf("OK");
    } else if (!strcmp(line, "RUN")) {
        sendf("OK run %s", arg);
        if (run_cb)
            run_cb(arg);
    } else if (!strcmp(line, "CRASH")) {
        sendf("OK crash %s", arg);
        if (!strcmp(arg, "arm9undef")) crash_test_arm9(0);
        else if (!strcmp(arg, "arm9abort")) crash_test_arm9(1);
        else if (!strcmp(arg, "arm7")) fifoSendValue32(ODSI_FIFO, ODSI_CMD_CRASHTEST);
        else if (!strcmp(arg, "hang")) crash_test_hang();
    } else if (!strcmp(line, "REBOOT")) {
        sendf("OK reboot");
        BOOTLOG("NET", "state=reboot_request");
        net_shutdown();
        systemReboot();
    } else if (!strcmp(line, "BYE")) {
        sendf("OK bye");
        net_close();
    } else {
        sendf("ERR unknown command '%s'", line);
    }
}

// --------------------------------------------------------------- state --

void net_close(void)
{
    if (sock >= 0) {
        closesocket(sock);
        sock = -1;
    }
    tm_mirror = NULL;
    if (st == NS_LINKED || st == NS_CONNECT) {
        st = NS_CONNECT;
        next_try_ms = tm_ms() + RETRY_MS;
        set_status("link closed, retry");
    }
}

void net_start(net_run_cb_t cb)
{
    run_cb = cb;
    if (st != NS_OFF)
        return;
    if (!load_cfg()) {
        set_status("no /OpenDSi/host.cfg");
        BOOTLOG("NET", "state=disabled reason=no_host_cfg");
        st = NS_FAILED;
        return;
    }
    set_status("wifi init");
    uint32_t t0 = tm_ms();
    if (!Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE)) {
        set_status("wifi init failed");
        BOOTLOG("NET", "state=failed reason=wifi_init");
        st = NS_FAILED;
        return;
    }
    // Scan first for 6 s. Log every AP. Then connect.
    Wifi_ScanMode();
    scan_start_ms = tm_ms();
    st = NS_SCAN;
    set_status("wifi scan");
    BOOTLOG("NET", "state=scan mode=%s ssid=%s init_ms=%lu",
            isDSiMode() ? "dsi" : "ds", cfg_ssid[0] ? cfg_ssid : "wfc_saved",
            (unsigned long)(tm_ms() - t0));
    return;
    st = NS_ASSOC;
    set_status("wifi connect");
}

static void try_connect(void)
{
    crash_wd_pause = true;   // connect() can block for some seconds
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        set_status("socket failed");
        next_try_ms = tm_ms() + RETRY_MS;
        return;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(cfg_port);
    a.sin_addr.s_addr = inet_addr(cfg_host);
    int rc = connect(sock, (struct sockaddr *)&a, sizeof(a));
    crash_wd_pause = false;
    if (rc != 0) {
        static int fails;
        if (++fails <= 3 || fails % 20 == 0)
            BOOTLOG("NET", "state=connect_failed host=%s port=%d errno=%d try=%d",
                    cfg_host, cfg_port, errno, fails);
        closesocket(sock);
        sock = -1;
        set_status("host not reachable, retry");
        next_try_ms = tm_ms() + RETRY_MS;
        return;
    }
    st = NS_LINKED;
    rxlen = 0;
    struct in_addr ip = { .s_addr = Wifi_GetIP() };
    char me[20];
    snprintf(me, sizeof(me), "%s", inet_ntoa(ip));
    snprintf(status_text, sizeof(status_text), "linked %s -> %s", me, cfg_host);
    tm_mirror = mirror_line;
    sendf("HELLO OpenDSi %s mode=%s ip=%s ms=%lu", ODSI_VERSION,
          isDSiMode() ? "DSi" : "DS", me, (unsigned long)tm_ms());
    BOOTLOG("NET", "state=linked ip=%s host=%s port=%d", me, cfg_host, cfg_port);
}

// Never give up: wait (5 s, 10 s, ... max 60 s), then scan again.
static int assoc_fails;
static uint32_t retry_at;
static void net_retry(const char *why)
{
    assoc_fails++;
    uint32_t wait = 5000u * (assoc_fails < 12 ? assoc_fails : 12);
    BOOTLOG("NET", "state=retry reason=%s try=%d wait_ms=%lu", why, assoc_fails,
            (unsigned long)wait);
    snprintf(status_text, sizeof(status_text), "%s, retry %d", why, assoc_fails);
    Wifi_DisconnectAP();
    retry_at = tm_ms() + wait;
    st = NS_RETRY;
}

void net_poll(void)
{
    switch (st) {
    case NS_RETRY:
        if (tm_ms() >= retry_at) {
            Wifi_ScanMode();
            scan_start_ms = tm_ms();
            st = NS_SCAN;
        }
        break;
    case NS_SCAN: {
        // Scan until the SSID shows (max 20 s), or 6 s for saved settings.
        uint32_t el = tm_ms() - scan_start_ms;
        int n = Wifi_GetNumAP();
        bool found = false;
        Wifi_AccessPoint match;
        if (cfg_ssid[0]) {
            for (int i = 0; i < n && !found; i++) {
                Wifi_AccessPoint ap;
                if (Wifi_GetAPData(i, &ap) == WIFI_RETURN_OK &&
                    ap.ssid_len == strlen(cfg_ssid) && !memcmp(ap.ssid, cfg_ssid, ap.ssid_len)) {
                    match = ap;
                    found = true;
                }
            }
        }
        bool done = found || el > (cfg_ssid[0] ? 20000u : 6000u);
        if (!done) {
            snprintf(status_text, sizeof(status_text), "scan: %d networks %lus", n,
                     (unsigned long)(el / 1000));
            break;
        }
        for (int i = 0; i < n; i++) {
            Wifi_AccessPoint ap;
            if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK)
                continue;
            BOOTLOG("NET_AP", "ssid=\"%.32s\" len=%d channel=%d rssi=%d security=%d group=%d "
                    "pair=%d auth=%d", ap.ssid, ap.ssid_len, ap.channel, ap.rssi,
                    ap.security_type, ap.group_crypt_type, ap.pair_crypt_type, ap.auth_type);
        }
        if (cfg_ssid[0]) {
            if (!found) {
                scan_fails++;
                BOOTLOG("NET", "state=retry reason=ssid_not_found aps_seen=%d try=%d", n,
                        scan_fails);
                snprintf(status_text, sizeof(status_text), "name not found, retry %d", scan_fails);
                Wifi_ScanMode();
                scan_start_ms = tm_ms();
                break;
            }
            Wifi_ConnectSecureAP(&match, cfg_pass, strlen(cfg_pass));
            BOOTLOG("NET", "state=assoc ssid=%s channel=%d security=%d scan_ms=%lu", cfg_ssid,
                    match.channel, match.security_type, (unsigned long)el);
        } else {
            Wifi_AutoConnect();
            BOOTLOG("NET", "state=assoc ssid=wfc_saved aps_seen=%d", n);
        }
        scan_start_ms = tm_ms();
        st = NS_ASSOC;
        set_status("wifi connect");
        break;
    }
    case NS_ASSOC: {
        int s = Wifi_AssocStatus();
        if (s == ASSOCSTATUS_ASSOCIATED) {
            struct in_addr gw, mask, d1, d2;
            struct in_addr ip = Wifi_GetIPInfo(&gw, &mask, &d1, &d2);
            char sip[20], sgw[20];
            snprintf(sip, sizeof(sip), "%s", inet_ntoa(ip));
            snprintf(sgw, sizeof(sgw), "%s", inet_ntoa(gw));
            assoc_fails = 0;
            BOOTLOG("NET", "state=associated ip=%s gateway=%s assoc_ms=%lu", sip, sgw,
                    (unsigned long)(tm_ms() - scan_start_ms));
            st = NS_CONNECT;
            next_try_ms = 0;
        } else if (s == ASSOCSTATUS_CANNOTCONNECT) {
            net_retry("cannot_connect");
        } else if (tm_ms() - scan_start_ms > 40000) {
            BOOTLOG("NET", "state=assoc_timeout last=%s", ASSOCSTATUS_STRINGS[s]);
            net_retry("assoc_timeout");
        } else {
            snprintf(status_text, sizeof(status_text), "wifi: %s",
                     ASSOCSTATUS_STRINGS[s]);
        }
        break;
    }
    case NS_CONNECT:
        if (Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED) {
            net_retry("ap_lost");   // the AP dropped us: join again
            break;
        }
        if (tm_ms() >= next_try_ms)
            try_connect();
        break;
    case NS_LINKED: {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(sock, &rs);
        struct timeval tv = { 0, 0 };
        if (select(sock + 1, &rs, NULL, NULL, &tv) <= 0)
            break;
        int n = recv(sock, rxbuf + rxlen, sizeof(rxbuf) - 1 - rxlen, 0);
        if (n <= 0) {
            net_close();
            break;
        }
        rxlen += n;
        rxbuf[rxlen] = 0;
        char *nl;
        while (sock >= 0 && (nl = memchr(rxbuf, '\n', rxlen))) {
            *nl = 0;
            char line[600];
            snprintf(line, sizeof(line), "%s", rxbuf);
            int used = nl - rxbuf + 1;
            memmove(rxbuf, rxbuf + used, rxlen - used);
            rxlen -= used;
            handle_line(line);
        }
        if (rxlen >= (int)sizeof(rxbuf) - 1)
            rxlen = 0;   // overlong line: drop it
        break;
    }
    default:
        break;
    }
}

bool net_linked(void) { return st == NS_LINKED; }

void net_shutdown(void)
{
    net_close();
    st = NS_OFF;
    if (Wifi_CheckInit()) {
        Wifi_DisableWifi();
        Wifi_Deinit();
        BOOTLOG("NET", "state=shutdown");
    }
}
