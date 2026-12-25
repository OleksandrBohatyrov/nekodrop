/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test-only IPv6 next header 253. No sockets or filesystem payloads. */
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>
#include "rx.h"
#include "tx.h"
#include "state.h"
#include "crc32.h"
#include "radio_client.h"
#include "radio_link.h"
#include "frame_fixup.h"

void advance_clock(uint64_t at);
int receive_action(struct radio_client *, struct awdl_state *, int);
int wait_for_frame(struct radio_client *);

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "exchange line %d: %s\n", __LINE__, #test); return 1; \
} } while (0)

enum { BLOCK = 512, COUNT = 5, ALL = (1 << COUNT)-1, HEADER = 48,
       CHUNK = 1, END = 2, ACK = 3 };
struct node {
    struct awdl_state state;
    struct ieee80211_state wifi;
    struct radio_client *client;
    struct ether_addr self, other;
    unsigned id, peer;
};
struct file {
    uint8_t bytes[BLOCK*COUNT];
    unsigned mask, duplicates, damaged;
};

static unsigned file_size(unsigned id) { return id == 1 ? 2049 : 2560; }

static void fixture(uint8_t *bytes, unsigned id) {
    for (unsigned i=0; i<file_size(id); ++i)
        bytes[i] = (uint8_t)(i*31 + id + (i/BLOCK)*71);
}

static int emit(const uint8_t *frame, int size) {
    CHECK(size >= 8 && size <= 4096);
    int skip = frame[2] | frame[3] << 8;
    CHECK(skip >= 8 && size-skip >= 40 && size-skip <= 2048);
    uint16_t len = (uint16_t)(size-skip);
    CHECK(fwrite(&len,sizeof(len),1,stdout) == 1);
    CHECK(fwrite(frame+skip,1,len,stdout) == len);
    return fflush(stdout) != 0;
}

static void ipv6(uint8_t *p, unsigned src, unsigned dst, unsigned length) {
    memset(p,0,40);
    p[0] = 0x60;
    p[4] = (uint8_t)(length >> 8);
    p[5] = (uint8_t)length;
    p[6] = 253;
    p[7] = 1;
    p[8] = p[24] = 0xfe;
    p[9] = p[25] = 0x80;
    p[23] = (uint8_t)src;
    p[39] = (uint8_t)dst;
}

static unsigned block_size(unsigned id, unsigned index) {
    return index == COUNT-1 ? file_size(id)-index*BLOCK : BLOCK;
}

/* Four metadata bytes followed by a little-endian fixture CRC and data. */
static int send_record(struct node *n, unsigned kind, unsigned round, unsigned value,
                       const uint8_t *source, int corrupt) {
    uint8_t payload[HEADER+BLOCK], frame[4096] = {0};
    unsigned size = 0;
    CHECK(kind != CHUNK || value < COUNT);
    if (kind == CHUNK) {
        size = block_size(n->id,value);
        memcpy(payload+HEADER,source+value*BLOCK,size);
    }
    ipv6(payload,n->id,n->peer,size+8);
    payload[40] = (uint8_t)kind;
    payload[41] = (uint8_t)round;
    payload[42] = (uint8_t)value;
    payload[43] = (uint8_t)n->id;
    memset(payload+44,0,4);
    uint32_t sum = crc32(payload,HEADER+size);
    memcpy(payload+44,&sum,4);
    int len = awdl_init_full_data_frame(frame,&n->self,&n->other,payload,
                                        HEADER+size,&n->state,&n->wifi);
    CHECK(len > HEADER && len <= (int)sizeof(frame));
    if (corrupt) frame[len-1] ^= 1;
    return emit(frame,len);
}

static int read_record(struct node *n, unsigned round, struct file *file,
                       unsigned *kind, unsigned *value) {
    uint8_t frame[RADIO_CLIENT_MAX_FRAME], expected[40];
    CHECK(!wait_for_frame(n->client));
    int len = radio_client_pop(n->client,frame);
    CHECK(len > 0 && frame_fixup_received(frame,len) == len);
    const struct buf *input = buf_new_const(frame,len);
    CHECK(input);
    struct buf *packet = NULL;
    struct awdl_rx_frames out = {&packet,&packet+1};
    int result = awdl_rx(input,&out,&n->state);
    buf_free(input);
    CHECK(result == RX_OK && out.next == &packet+1 && packet);
    const uint8_t *eth = buf_data(packet);
    CHECK(buf_len(packet) >= 14+HEADER && buf_len(packet) <= 14+HEADER+BLOCK);
    CHECK(!memcmp(eth,&n->self,6) && !memcmp(eth+6,&n->other,6));
    CHECK(eth[12] == 0x86 && eth[13] == 0xdd);
    unsigned size = buf_len(packet)-14-HEADER;
    uint8_t p[HEADER+BLOCK];
    memcpy(p,eth+14,HEADER+size);
    buf_free(packet);
    ipv6(expected,n->peer,n->id,size+8);
    CHECK(!memcmp(p,expected,40) && p[41] == round && p[43] == n->peer);
    *kind = p[40];
    *value = p[42];
    uint32_t sum;
    memcpy(&sum,p+44,4);
    memset(p+44,0,4);
    if (sum != crc32(p,HEADER+size)) {
        CHECK(*kind == CHUNK);
        ++file->damaged;
        return 0;
    }
    if (*kind == CHUNK) {
        CHECK(*value < COUNT && size == block_size(n->peer,*value));
        uint8_t *dest = file->bytes + BLOCK * *value;
        unsigned bit = 1u << *value;
        if (file->mask & bit) {
            CHECK(!memcmp(dest,p+HEADER,size));
            ++file->duplicates;
        } else {
            memcpy(dest,p+HEADER,size);
            file->mask |= bit;
        }
    } else {
        CHECK(!size && ((*kind == END && !*value) || (*kind == ACK && *value <= ALL)));
    }
    return 0;
}

/* Mesh mode exchanges Ethernet frames. OWL supplies its own link headers. */
static int relay(struct node *n, uint64_t time, int raw_ip, int mesh) {
    CHECK(_setmode(_fileno(stdin),_O_BINARY) != -1);
    for (unsigned step=0; step<(raw_ip ? 256u : 64u); ++step) {
        uint16_t len;
        CHECK(fread(&len,sizeof(len),1,stdin) == 1);
        if (!len) return 0;
        advance_clock(time += 65536);
        uint8_t ip[1294], frame[RADIO_CLIENT_MAX_FRAME] = {0};
        unsigned offset = raw_ip ? 0 : 40;
        unsigned limit = mesh ? 1294 : raw_ip ? 1280 : 1024;
        if (len != UINT16_MAX) {
            CHECK(len <= limit && fread(ip+offset,1,len,stdin) == len);
            if (!raw_ip) ipv6(ip,n->id,n->peer,len);
            struct ether_addr dst = n->other;
            if (mesh) {
                CHECK(len >= 62 && !memcmp(ip+6,&n->self,6) && ip[12] == 0x86 && ip[13] == 0xdd);
                memcpy(&dst,ip,6);
            }
            unsigned skip = mesh ? 14 : 0;
            int size = awdl_init_full_data_frame(frame,&n->self,&dst,ip+skip,
                                                offset+len-skip,&n->state,&n->wifi);
            CHECK(!emit(frame,size));
            continue;
        }
        CHECK(!wait_for_frame(n->client));
        int size = radio_client_pop(n->client,frame);
        CHECK(size > 0 && frame_fixup_received(frame,size) == size);
        const struct buf *input = buf_new_const(frame,size);
        CHECK(input);
        struct buf *packet = NULL;
        struct awdl_rx_frames out = {&packet,&packet+1};
        int result = awdl_rx(input,&out,&n->state);
        buf_free(input);
        CHECK(result == RX_OK && packet && out.next == &packet+1);
        unsigned strip = mesh ? 0 : 14+offset;
        CHECK(buf_len(packet) > 54 && (unsigned)buf_len(packet) <= strip+limit);
        const uint8_t *eth = buf_data(packet);
        len = (uint16_t)(buf_len(packet)-strip);
        if (!raw_ip) ipv6(ip,n->peer,n->id,len);
        if (mesh) {
            struct ether_addr src;
            struct awdl_peer *peer = NULL;
            memcpy(&src,eth+6,6);
            CHECK(awdl_peer_get(n->state.peers.peers,&src,&peer) == PEERS_OK && peer && peer->is_valid);
            CHECK((eth[0] & 1) || !memcmp(eth,&n->self,6));
        } else CHECK(!memcmp(eth,&n->self,6) && !memcmp(eth+6,&n->other,6));
        CHECK(eth[12] == 0x86 && eth[13] == 0xdd);
        if (!raw_ip) CHECK(!memcmp(eth+14,ip,40));
        CHECK(fwrite(&len,sizeof(len),1,stdout) == 1);
        CHECK(fwrite(eth+strip,1,len,stdout) == len && !fflush(stdout));
        buf_free(packet);
    }
    return 1;
}

int exchange_files(const char *mode, struct radio_client *client, unsigned id) {
    CHECK(_setmode(_fileno(stdout),_O_BINARY) != -1);
    unsigned peer = id == 1 ? 7 : 1;
    struct node n = {.client=client, .id=id, .peer=peer,
                     .self={{2,0,0,0,0,(uint8_t)id}}, .other={{2,0,0,0,0,(uint8_t)peer}}};
    uint64_t time = 100000000;
    advance_clock(time);
    int mesh = !strcmp(mode,"mesh");
    awdl_init_state(&n.state,id == 1 ? "left" : id == 7 ? "right" : "third",&n.self,CHAN_OPCLASS_149,time);
    n.state.channel.current = CHAN_OPCLASS_149;
    ieee80211_init_state(&n.wifi);
    CHECK(!awdl_peers_length(n.state.peers.peers));
    for (int i=0; i<2; ++i) {
        advance_clock(time += 65536);
        uint8_t frame[4096] = {0};
        int len = awdl_init_full_action_frame(frame,&n.state,&n.wifi,i ? AWDL_ACTION_MIF : AWDL_ACTION_PSF);
        CHECK(!emit(frame,len));
        CHECK(!receive_action(client,&n.state,RX_OK));
        if (mesh) CHECK(!receive_action(client,&n.state,RX_OK));
        awdl_election_run(&n.state.election,&n.state.peers);
    }
    struct awdl_peer *found = NULL;
    CHECK(awdl_peer_get(n.state.peers.peers,&n.other,&found) == PEERS_OK);
    CHECK(found && found->is_valid && found->sent_mif);
    if (mesh) CHECK(awdl_peers_length(n.state.peers.peers) == 2);
    if (mesh || !strcmp(mode,"relay") || !strcmp(mode,"ip")) {
        CHECK(!relay(&n,time,mesh || !strcmp(mode,"ip"),mesh));
        const uint8_t idle = 0;
        CHECK(!radio_client_send(client,RADIO_LINK_SET_CHANNEL,&idle,1));
        awdl_peers_free(n.state.peers.peers);
        return 0;
    }

    int reorder = !strcmp(mode,"reorder"), duplicate = !strcmp(mode,"duplicate");
    int loss = !strcmp(mode,"loss"), corrupt = !strcmp(mode,"corrupt");
    int exhausted = !strcmp(mode,"exhausted");
    CHECK(reorder || duplicate || loss || corrupt || exhausted || !strcmp(mode,"clean"));
    uint8_t source[BLOCK*COUNT], expected[BLOCK*COUNT];
    fixture(source,id);
    struct file file = {0};
    /* Different holes distinguish the remote ACK from the local receive mask. */
    unsigned missing = id == 1 ? 2 : 4;
    unsigned incoming = peer == 1 ? 2 : 4;
    unsigned ack = 0, sent = 0, rounds = 0;
    for (unsigned round=0; round<2; ++round) {
        ++rounds;
        advance_clock(time += 65536);
        for (unsigned i=0; i<COUNT; ++i) {
            unsigned index = reorder ? COUNT-1-i : i;
            if (ack & (1u << index)) continue;
            ++sent;
            if (index == missing && (exhausted || (loss && !round))) continue;
            CHECK(!send_record(&n,CHUNK,round,index,source,corrupt && !round && index == missing));
            if (duplicate && index == 1) CHECK(!send_record(&n,CHUNK,round,index,source,0));
        }
        CHECK(!send_record(&n,END,round,0,NULL,0));
        unsigned kind, value;
        for (unsigned i=0; ; ++i) {
            CHECK(i <= COUNT+1);
            CHECK(!read_record(&n,round,&file,&kind,&value));
            if (kind == END) break;
            CHECK(kind == CHUNK);
        }
        CHECK(!send_record(&n,ACK,round,file.mask,NULL,0));
        CHECK(!read_record(&n,round,&file,&kind,&ack) && kind == ACK);
        CHECK(found->last_data == time);
        if (ack == ALL && file.mask == ALL) break;
        CHECK(ack == (ALL ^ (1u << missing)) && file.mask == (ALL ^ (1u << incoming)));
    }
    CHECK(rounds == 1u + (loss || corrupt || exhausted) && sent == COUNT+rounds-1);
    CHECK(file.damaged == (unsigned)corrupt && file.duplicates == (unsigned)duplicate);
    if (exhausted) {
        CHECK(file.mask != ALL && ack != ALL);
        memset(&file,0,sizeof(file));
    } else {
        CHECK(file.mask == ALL && ack == ALL);
        fixture(expected,peer);
        CHECK(!memcmp(expected,file.bytes,file_size(peer)));
    }
    if (id == 1)
        fprintf(stderr,"OWL %s received=%u acknowledged=%u rounds=%u\n",mode,
                exhausted ? 0 : file_size(peer),exhausted ? 0 : file_size(id),rounds);
    const uint16_t stop = 0;
    const uint8_t idle = 0;
    CHECK(fwrite(&stop,sizeof(stop),1,stdout) == 1 && !fflush(stdout));
    CHECK(!radio_client_send(client,RADIO_LINK_SET_CHANNEL,&idle,1));
    awdl_peers_free(n.state.peers.peers);
    return 0;
}
