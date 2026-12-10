/**
 * host_ohos.c - small HarmonyOS platform helpers used by the UxPlay core.
 *
 * UxPlay normally derives the AirPlay device id from a system MAC address and the
 * advertised name from the host name.  Neither is conveniently available to native
 * code on HarmonyOS, so ArkTS passes a fixed device id + friendly name through NAPI
 * and we keep only the parsing/formatting helpers native.
 *
 * GPLv3, same as the rest of the UxPlay-derived code in this directory.
 */

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>

#include "host_ohos.h"

#define HOST_MAX_HWADDR_LEN 6

/* default device id: 02:48:43:41:53:54 (locally administered, "HC AST") */
static unsigned char g_hw_addr[HOST_MAX_HWADDR_LEN] = { 0x02, 0x48, 0x43, 0x41, 0x53, 0x54 };
static int g_hw_addr_len = HOST_MAX_HWADDR_LEN;
static char g_name[128] = HOST_DEFAULT_NAME;
static char g_pem_path[512] = "";

void host_set_mac_address(const unsigned char *addr, int len)
{
    if (!addr || len <= 0 || len > HOST_MAX_HWADDR_LEN) {
        return;
    }
    memset(g_hw_addr, 0, sizeof(g_hw_addr));
    memcpy(g_hw_addr, addr, (size_t) len);
    g_hw_addr_len = len;
}

const unsigned char *host_get_mac_address(int *len)
{
    if (len) {
        *len = g_hw_addr_len;
    }
    return g_hw_addr;
}

static int host_hex_nibble(char c)
{
    if (c >= 0 && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int host_parse_mac_address(const char *str)
{
    unsigned char out[HOST_MAX_HWADDR_LEN];
    int n = 0;
    const char *p = str;

    if (!str) {
        return -1;
    }
    memset(out, 0, sizeof(out));
    while (*p && n < HOST_MAX_HWADDR_LEN) {
        int hi = host_hex_nibble(*p);
        int lo;
        if (hi < 0) {
            return -1;
        }
        p++;
        lo = host_hex_nibble(*p);
        if (lo < 0) {
            return -1;
        }
        p++;
        out[n++] = (unsigned char) ((hi << 4) | lo);
        if (*p == ':' || *p == '-') {
            p++;
        } else if (*p != 0) {
            return -1;
        }
    }
    if (n != HOST_MAX_HWADDR_LEN || *p != 0) {
        return -1;
    }
    host_set_mac_address(out, HOST_MAX_HWADDR_LEN);
    return 0;
}

void host_set_name(const char *name)
{
    if (!name || !*name) {
        return;
    }
    /* DNS-SD labels are limited to 63 bytes; keep some headroom */
    strncpy(g_name, name, sizeof(g_name) - 1);
    g_name[sizeof(g_name) - 1] = 0;
}

const char *host_get_name(void)
{
    return g_name;
}

void host_set_pem_path(const char *path)
{
    if (!path) {
        g_pem_path[0] = 0;
        return;
    }
    strncpy(g_pem_path, path, sizeof(g_pem_path) - 1);
    g_pem_path[sizeof(g_pem_path) - 1] = 0;
}

const char *host_get_pem_path(void)
{
    return g_pem_path;
}

void host_dump_txt(const char *label, const char *txt, int len)
{
    int i = 0;
    fprintf(stdout, "[txt] %s (%d bytes)\n", label ? label : "?", len);
    while (i < len) {
        int item = (unsigned char) txt[i];
        if (item <= 0 || i + 1 + item > len) {
            break;
        }
        fprintf(stdout, "  %.*s\n", item, txt + i + 1);
        i += 1 + item;
    }
    fflush(stdout);
}
