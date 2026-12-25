/*
 * Devasa - control your PC from a phone or tablet browser
 * Copyright (C) 2026 Dogukan Sahil and Devasa contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The computer's IPv4 addresses, for the join address and the QR code.
 * Windows: GetAdaptersAddresses; POSIX: getifaddrs. Never sends a packet.
 */
#ifndef RC_NETIF_H
#define RC_NETIF_H

enum {
    RC_NETIF_OTHER = 0,
    RC_NETIF_ETHERNET,
    RC_NETIF_WIFI,
    RC_NETIF_VIRTUAL /* VPN, virtual machine and container adapters */
};

typedef struct rc_netif {
    char name[128]; /* UTF-8: "Ethernet", "Wi-Fi", "wlp2s0" ... */
    char ip[48];    /* dotted IPv4 */
    int kind;       /* RC_NETIF_* */
    int is_default; /* carries the default route */
} rc_netif;

/* Fills out with the adapters that are up and have an IPv4 address,
 * leaving out loopback and link-local (169.254.x.x) addresses. The order is
 * the one to offer the user: the default route first, then Ethernet and
 * Wi-Fi, then virtual adapters. Returns the count; when there is no
 * address at all, one entry "Loopback" 127.0.0.1 is returned. */
int rc_netif_list(rc_netif *out, int max);

#endif
