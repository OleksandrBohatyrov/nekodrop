/* SPDX-License-Identifier: GPL-3.0-or-later */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radio_client.h"
#include "radio_link.h"
#include "frame_fixup.h"

_Static_assert(RADIO_CLIENT_MAX_FRAME == 12800, "NekoDrop patch required");
HANDLE ax_endpoint;
static HANDLE gone;
static void disconnected(void) { SetEvent(gone); }

#define REQUIRE(expr) do { if (!(expr)) { \
    fprintf(stderr, "client line %d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

#ifdef AX_OWL
int generate(const char *mode);
int exchange_files(const char *mode, struct radio_client *client, unsigned id);
int discover(const char *mode, struct radio_client *client);
int wait_for_frame(struct radio_client *client) {
    while (!radio_client_has_frame(client))
        REQUIRE(WaitForSingleObject(radio_client_rx_event(client), 5000) == WAIT_OBJECT_0);
    return 0;
}
#endif

int main(int argc, char **argv) {
#ifdef AX_OWL
    if (argc == 3 && !strcmp(argv[1], "--generate")) return generate(argv[2]);
#endif
    REQUIRE(argc == 4 && strcmp(argv[1], "--ax-private") == 0);
    ax_endpoint = (HANDLE)(uintptr_t)strtoull(argv[2], NULL, 10);
    REQUIRE(GetFileType(ax_endpoint) == FILE_TYPE_PIPE);
    gone = CreateEventA(NULL, TRUE, FALSE, NULL);
    REQUIRE(gone);
    struct radio_client *client = radio_client_open(disconnected);
    if (!strcmp(argv[3], "version")) {
        REQUIRE(!client);
        CloseHandle(gone);
        return 0;
    }
    REQUIRE(client && radio_client_channel(client) == 6 && radio_client_width_mhz(client) == 20);
    const uint8_t bssid[] = {0,0x25,0,0xff,0x94,0x73};
    uint8_t address[] = {2,0,0,0,0,1};
#ifdef AX_OWL
    int pair = !strncmp(argv[3],"pair_",5);
    if (pair) {
        REQUIRE(argv[3][5] == 'a' || argv[3][5] == 'b' || !strcmp(argv[3],"pair_cmesh"));
        if (argv[3][5] == 'c') address[5] = 8;
        if (argv[3][5] == 'b') address[5] = 7;
    }
#endif
    const uint8_t channel = 149;
    REQUIRE(!radio_client_send(client, RADIO_LINK_SET_BSSID_FILTER, bssid, 6));
    REQUIRE(!radio_client_send(client, RADIO_LINK_SET_ADDRESS, address, 6));
    REQUIRE(!radio_client_send(client, RADIO_LINK_SET_CHANNEL, &channel, 1));
#ifdef AX_OWL
    if (pair) {
        REQUIRE(!exchange_files(argv[3]+6,client,address[5]));
    } else {
        REQUIRE(!discover(argv[3], client));
    }
#else
    uint8_t frame[RADIO_CLIENT_MAX_FRAME];
    if (!strcmp(argv[3], "exchange") || !strcmp(argv[3], "queue_limit")) {
        for (int i = 0; i < 2; ++i) {
            while (!radio_client_has_frame(client))
                REQUIRE(WaitForSingleObject(radio_client_rx_event(client), 5000) == WAIT_OBJECT_0);
            int length = radio_client_pop(client, frame);
            REQUIRE(length == 134 && frame[2] == 14 && frame[3] == 0);
            REQUIRE(frame[8] == 0x71 && frame[9] == 0x16 && frame[12] == 214);
            REQUIRE(!memcmp(frame+18, address, 6) && !memcmp(frame+30, bssid, 6));
            REQUIRE(frame[29] == 7+i); /* two different source addresses, in order */
            REQUIRE(frame_fixup_received(frame, length) == length);
            int end = 0;
            REQUIRE(awdl_action_tlvs(frame, length, &end) == 54 && end == length);
            REQUIRE(frame[54] == 21 && frame[55] == 2 && frame[93] == 18);
        }
        /* The client reports pipe delivery only. The AX side must reject TX. */
        REQUIRE(!radio_client_send(client, RADIO_LINK_TX, frame, 134));
    }
#endif
    REQUIRE(WaitForSingleObject(gone, 5000) == WAIT_OBJECT_0);
    REQUIRE(!radio_client_has_frame(client));
#ifndef AX_OWL
    REQUIRE(!radio_client_pop(client, frame));
#endif
    radio_client_close(client);
    CloseHandle(gone);
    return 0;
}
