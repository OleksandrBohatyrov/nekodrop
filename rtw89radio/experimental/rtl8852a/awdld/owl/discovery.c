/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Two separate invocations. Only serialized action frames cross from the
 * virtual sender into the AX simulator. No peer table is shared or seeded. */
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include "rx.h"
#include "tx.h"
#include "state.h"
#include "version.h"
#include "radio_client.h"
#include "radio_link.h"
#include "frame_fixup.h"

int wait_for_frame(struct radio_client *client);

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "OWL line %d: %s\n", __LINE__, #test); return 1; \
} } while (0)

static const struct ether_addr local = {{2,0,0,0,0,1}};
static const struct ether_addr remote[] = {{{2,0,0,0,0,7}}, {{2,0,0,0,0,8}}};
static const char *names[] = {"virtual-one", "virtual-two"};
static uint64_t now;
void advance_clock(uint64_t at) { now = at; }
uint64_t clock_time_us(void) { return now; }

static uint64_t instant(const char *mode, int i) {
    return 100000000ULL + 65536ULL*i +
        (i == 3 && !strcmp(mode,"owl_discovery") ? 10000000ULL : 0);
}

static void init(struct awdl_state *s, const char *name, const struct ether_addr *addr) {
    awdl_init_state(s, name, addr, CHAN_OPCLASS_149, now);
    s->channel.current = CHAN_OPCLASS_149;
}

int generate(const char *mode) {
    CHECK(_setmode(_fileno(stdout), _O_BINARY) != -1);
    struct awdl_state sender[2] = {0};
    struct ieee80211_state wifi[2] = {0};
    /* Master starts 4 TU earlier. RX must actually move its AW boundary. */
    now = instant(mode,0) - 4096;
    for (int k=0; k<2; ++k) {
        init(&sender[k],names[k],!strcmp(mode,"owl_self") ? &local : &remote[k]);
        ieee80211_init_state(&wifi[k]);
        if (!strcmp(mode,"owl_incomplete")) sender[k].dev_class = 0;
    }
    for (int i=0; i<4; ++i) {
        now = instant(mode,i);
        int election = !strcmp(mode,"owl_election");
        int k = election && (i == 1 || i == 2);
        int mif = election ? i < 2 : i%2;
        uint8_t bytes[4096] = {0};
        int n = awdl_init_full_action_frame(bytes,&sender[k],&wifi[k],
                                           mif ? AWDL_ACTION_MIF : AWDL_ACTION_PSF);
        CHECK(n > 8 && n <= (int)sizeof(bytes));
        int offset = bytes[2] | (bytes[3] << 8);
        CHECK(offset >= 8 && n-offset >= 40 && n-offset <= 2048);
        if (!strcmp(mode,"owl_invalid")) bytes[offset+29] = 0; /* AWDL compatibility version */
        uint16_t size = (uint16_t)(n-offset);
        CHECK(fwrite(&size, sizeof(size),1,stdout) == 1);
        CHECK(fwrite(bytes+offset,1,size,stdout) == size);
    }
    for (int k=0; k<2; ++k) awdl_peers_free(sender[k].peers.peers);
    return fflush(stdout) != 0;
}

static void count_valid(struct awdl_peer *peer, void *arg) {
    if (peer->is_valid) ++*(unsigned *)arg;
}

static void tick(struct awdl_state *s, uint64_t at) {
    now = at;
    s->peers.sync_after = now - AWDL_PEER_SYNC_TIMEOUT_US;
    awdl_peers_remove(s->peers.peers,now-s->peers.timeout,s->peer_remove_cb,s->peer_remove_cb_data);
    awdl_election_run(&s->election,&s->peers);
}

int receive_action(struct radio_client *client, struct awdl_state *s, int expected) {
    uint8_t bytes[RADIO_CLIENT_MAX_FRAME];
    CHECK(!wait_for_frame(client));
    int length = radio_client_pop(client,bytes);
    CHECK(length > 54);
    length = frame_fixup_received(bytes,length);
    const struct buf *frame = buf_new_const(bytes,length);
    CHECK(frame);
    struct buf *packets[512];
    struct awdl_rx_frames out = {packets,packets+512};
    int result = awdl_rx(frame,&out,s);
    buf_free(frame);
    for (struct buf **it = packets; it < out.next; ++it) buf_free(*it);
    CHECK(out.next == packets);
    CHECK(result == expected);
    return 0;
}

int discover(const char *mode, struct radio_client *client) {
    struct awdl_state s = {0};
    unsigned added = 0, removed = 0;
    now = instant(mode,0);
    init(&s,"receiver",&local);
    s.peer_cb = s.peer_remove_cb = count_valid;
    s.peer_cb_data = &added;
    s.peer_remove_cb_data = &removed;
    int election = !strcmp(mode,"owl_election");
    int incomplete = !strcmp(mode,"owl_incomplete");
    int expected = !strcmp(mode,"owl_weak") ? RX_IGNORE_RSSI :
                   !strcmp(mode,"owl_self") ? RX_IGNORE_FROM_SELF :
                   !strcmp(mode,"owl_invalid") ? RX_IGNORE : RX_OK;
    CHECK(awdl_peers_length(s.peers.peers) == 0);
    for (int i=0; i<4; ++i) {
        now = instant(mode,i);
        /* Drive the next fixed-channel slot only after processing the last one. */
        const uint8_t channel = 149;
        if (i) CHECK(!radio_client_send(client,RADIO_LINK_SET_CHANNEL,&channel,1));
        CHECK(!receive_action(client,&s,expected));
        awdl_election_run(&s.election,&s.peers);
        if (expected != RX_OK) {
            CHECK(!added && !awdl_peers_length(s.peers.peers) && !s.election.height);
            continue;
        }
        int k = election && (i == 1 || i == 2);
        struct awdl_peer *peer = NULL;
        CHECK(awdl_peer_get(s.peers.peers,&remote[k],&peer) == PEERS_OK);
        CHECK(peer && peer->last_update == now && peer->last_rssi == -42);
        CHECK(peer->version == awdl_version(3,4) && peer->supports_v2);
        if (incomplete || (!election && i == 0)) {
            CHECK(!peer->is_valid && !added && !s.election.height);
            continue;
        }
        CHECK(peer->is_valid && peer->sent_mif && peer->devclass == AWDL_DEVCLASS_MACOS);
        CHECK(!strcmp(peer->name,names[k]));
        for (int n=0; n<AWDL_CHANSEQ_LENGTH; ++n)
            CHECK(awdl_chan_num(peer->sequence[n],AWDL_CHAN_ENC_OPCLASS) == 149);
        CHECK(s.election.height == 1);
        CHECK(awdl_election_is_sync_master(&s.election,&remote[election && i > 0]));
        if (i == 2) {
            CHECK(s.sync.meas_total == 1 && s.sync.last_update == now-4096);
            CHECK(awdl_sync_next_aw_tu(now,&s.sync) == 60);
            if (!election) {
                CHECK(added == 1 && !removed);
                uint64_t last = now;
                tick(&s,last+AWDL_PEER_SYNC_TIMEOUT_US);
                CHECK(s.election.height == 1);
                tick(&s,last+AWDL_PEER_SYNC_TIMEOUT_US+1);
                CHECK(!s.election.height && !removed);
                tick(&s,last+s.peers.timeout);
                CHECK(!removed && awdl_peers_length(s.peers.peers) == 1);
                tick(&s,last+s.peers.timeout+1);
                CHECK(removed == 1 && !awdl_peers_length(s.peers.peers));
            }
        }
    }
    CHECK(s.stats.rx_action == (expected == RX_OK ? 4u : 0u));
    if (election) {
        CHECK(added == 2 && awdl_peers_length(s.peers.peers) == 2);
        tick(&s,instant(mode,2)+AWDL_PEER_SYNC_TIMEOUT_US+1);
        CHECK(awdl_election_is_sync_master(&s.election,&remote[0]));
    } else if (expected == RX_OK && !incomplete) {
        CHECK(added == 2 && removed == 1 && awdl_peers_length(s.peers.peers) == 1);
    } else {
        CHECK(!added && !removed && !s.sync.meas_total);
    }
    const uint8_t idle = 0;
    CHECK(!radio_client_send(client,RADIO_LINK_SET_CHANNEL,&idle,1));
    printf("OWL %s: valid callbacks=%u removals=%u sync samples=%llu\n",mode,added,removed,
           (unsigned long long)s.sync.meas_total);
    awdl_peers_free(s.peers.peers);
    return 0;
}
