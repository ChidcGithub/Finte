#include "finte/verb.h"

static fthread_t *wait_pop(fthread_t **head)
{
    fthread_t *t = *head;
    if (t) {
        *head = t->wait_next;
        t->wait_next = NULL;
    }
    return t;
}

static void chan_wake_all(fchan_t *ch)
{
    fthread_t *w = ch->wait_send;
    ch->wait_send = NULL;
    while (w) {
        fthread_t *next = w->wait_next;
        w->wait_next = NULL;
        w->wait_chan = NULL;
        w->wait_send = 0;
        finte_sched_wake_thread(w);
        w = next;
    }
    w = ch->wait_recv;
    ch->wait_recv = NULL;
    while (w) {
        fthread_t *next = w->wait_next;
        w->wait_next = NULL;
        w->wait_chan = NULL;
        w->wait_send = 0;
        finte_sched_wake_thread(w);
        w = next;
    }
}

void finte_chan_release_queue(fchan_t *ch)
{
    if (!ch) {
        return;
    }
    /* Wake and detach any blocked send/receive waiters before the ring is
     * cleared and the channel slot is reused. */
    chan_wake_all(ch);
    for (uint16_t i = 0; i < ch->count; i++) {
        uint16_t idx = (uint16_t)((ch->head + i) % ch->capacity);
        for (uint8_t c = 0; c < ch->qcap_count[idx]; c++) {
            if (finte_handle_valid(ch->qcaps[idx][c].handle)) {
                finte_node_unref(ch->qcaps[idx][c].handle);
            }
            ch->qcaps[idx][c].handle = FINTE_HANDLE_NONE;
        }
        ch->qcap_count[idx] = 0;
    }
    ch->count = 0;
    ch->head = 0;
    ch->tail = 0;
}

/* ---- Endpoint objects -------------------------------------------------- */

static fendpoint_t *endpoint_by_handle(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    if (!n || n->type != FINTE_NODE_ENDPOINT ||
        n->index >= FINTE_MAX_ENDPOINTS) {
        return NULL;
    }
    fendpoint_t *ep = &finte_core.endpoints[n->index];
    return ep->in_use ? ep : NULL;
}

static fchan_t *channel_from_node(fnode_t *n, fendpoint_t **ep_out)
{
    if (ep_out) {
        *ep_out = NULL;
    }
    if (!n) {
        return NULL;
    }
    if (n->type == FINTE_NODE_CHANNEL && n->index < FINTE_MAX_CHANNELS) {
        fchan_t *ch = &finte_core.channels[n->index];
        return ch->in_use ? ch : NULL;
    }
    if (n->type != FINTE_NODE_ENDPOINT || n->index >= FINTE_MAX_ENDPOINTS) {
        return NULL;
    }
    fendpoint_t *ep = &finte_core.endpoints[n->index];
    if (!ep->in_use) {
        return NULL;
    }
    fnode_t *cn = finte_node_get(ep->channel);
    if (!cn || cn->type != FINTE_NODE_CHANNEL ||
        cn->index >= FINTE_MAX_CHANNELS) {
        return NULL;
    }
    fchan_t *ch = &finte_core.channels[cn->index];
    if (!ch->in_use) {
        return NULL;
    }
    if (ep_out) {
        *ep_out = ep;
    }
    return ch;
}

static void endpoint_mark_peer(fendpoint_t *ep, int dead)
{
    if (!ep || !finte_handle_valid(ep->peer)) {
        return;
    }
    fendpoint_t *peer = endpoint_by_handle(ep->peer);
    if (!peer || peer->closed) {
        return;
    }
    if (dead) {
        peer->peer_dead = 1;
    } else {
        peer->peer_closed = 1;
    }
}

static void endpoint_close_internal(fendpoint_t *ep, int dead)
{
    if (!ep || !ep->in_use) {
        return;
    }
    if (!ep->closed) {
        ep->closed = 1;
        endpoint_mark_peer(ep, dead);
    }
    fnode_t *cn = finte_node_get(ep->channel);
    if (cn && cn->type == FINTE_NODE_CHANNEL &&
        cn->index < FINTE_MAX_CHANNELS) {
        chan_wake_all(&finte_core.channels[cn->index]);
    }
}

int finte_endpoint_create_pair(const char *name, uint16_t capacity,
                               fhandle_t *out_a, fhandle_t *out_b)
{
    if (!out_a || !out_b) {
        return FINTE_ERR_INVAL;
    }
    uint32_t slots[2] = { FINTE_MAX_ENDPOINTS, FINTE_MAX_ENDPOINTS };
    uint32_t found = 0;
    for (uint32_t i = 0; i < FINTE_MAX_ENDPOINTS && found < 2; i++) {
        if (!finte_core.endpoints[i].in_use) {
            slots[found++] = i;
        }
    }
    if (found < 2) {
        return FINTE_ERR_NOMEM;
    }
    fhandle_t ch = finte_channel_create(name, capacity);
    if (!finte_handle_valid(ch)) {
        return FINTE_ERR_NOMEM;
    }
    fhandle_t ha = finte_node_alloc(FINTE_NODE_ENDPOINT, slots[0], 0);
    if (!finte_handle_valid(ha)) {
        finte_node_unref(ch);
        return FINTE_ERR_NOMEM;
    }
    fhandle_t hb = finte_node_alloc(FINTE_NODE_ENDPOINT, slots[1], 0);
    if (!finte_handle_valid(hb)) {
        finte_node_unref(ha);
        finte_node_unref(ch);
        return FINTE_ERR_NOMEM;
    }
    fendpoint_t *a = &finte_core.endpoints[slots[0]];
    fendpoint_t *b = &finte_core.endpoints[slots[1]];
    finte_memset(a, 0, sizeof(*a));
    finte_memset(b, 0, sizeof(*b));
    a->in_use = 1;
    a->channel = ch;
    a->peer = hb;
    a->self = ha;
    b->in_use = 1;
    b->channel = ch;
    b->peer = ha;
    b->self = hb;
    finte_node_ref(ch);
    finte_node_ref(ch);
    *out_a = ha;
    *out_b = hb;
    return 0;
}

void finte_endpoint_release(fendpoint_t *ep)
{
    if (!ep || !ep->in_use) {
        return;
    }
    if (!ep->closed) {
        endpoint_close_internal(ep, 1);
    }
    fhandle_t ch = ep->channel;
    ep->in_use = 0;
    ep->closed = 0;
    ep->peer_closed = 0;
    ep->peer_dead = 0;
    ep->channel = FINTE_HANDLE_NONE;
    ep->peer = FINTE_HANDLE_NONE;
    ep->self = FINTE_HANDLE_NONE;
    if (finte_handle_valid(ch)) {
        finte_node_unref(ch);
    }
}

int finte_endpoint_is_live(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    if (!n) {
        return 0;
    }
    if (n->type == FINTE_NODE_CHANNEL && n->index < FINTE_MAX_CHANNELS) {
        fchan_t *ch = &finte_core.channels[n->index];
        return ch->in_use && !ch->closed;
    }
    if (n->type != FINTE_NODE_ENDPOINT || n->index >= FINTE_MAX_ENDPOINTS) {
        return 0;
    }
    fendpoint_t *ep = &finte_core.endpoints[n->index];
    return ep->in_use && !ep->closed && !ep->peer_closed && !ep->peer_dead;
}

static int endpoint_send_blocked(fendpoint_t *ep)
{
    return ep && (ep->closed || ep->peer_closed || ep->peer_dead);
}

static int endpoint_recv_blocked(fendpoint_t *ep)
{
    return ep && (ep->closed || ep->peer_closed || ep->peer_dead);
}

fret_t finte_chan_send(fflow_t *f, uint16_t cap, fmsg_t *msg, uint32_t flags)
{
    if (!f || !msg) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    if (msg->len > FINTE_MSG_DATA || msg->cap_count > FINTE_MSG_CAPS) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    fcap_t c;
    int rc = finte_cap_check(f, cap, FINTE_R_SEND, &c);
    if (rc < 0) {
        return finte_ret(rc, 0);
    }
    fnode_t *n = finte_node_get(c.handle);
    fendpoint_t *ep = NULL;
    fchan_t *ch = channel_from_node(n, &ep);
    if (!ch) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }

    /* Resolve attached caps before we block, so a bad message cannot be
     * enqueued after an arbitrary wait. */
    fcap_t attach[FINTE_MSG_CAPS];
    for (uint8_t i = 0; i < msg->cap_count; i++) {
        int r = finte_cap_check(f, msg->caps[i], FINTE_R_GRANT, &attach[i]);
        if (r < 0) {
            return finte_ret(r, 0);
        }
    }

    for (;;) {
        if (f->abort) {
            return finte_ret(FINTE_ERR_STATE, 0);
        }
        if (ch->closed || endpoint_send_blocked(ep)) {
            return finte_ret(FINTE_ERR_STATE, 0);
        }
        if (ch->count < ch->capacity) {
            break;
        }
        if (flags & FINTE_MSG_NONBLOCK) {
            return finte_ret(FINTE_ERR_AGAIN, 0);
        }
        finte_flow_block(f, ch, 1);
    }

    uint16_t at = ch->tail;
    finte_memcpy(&ch->ring[at], msg, sizeof(*msg));
    ch->qcap_count[at] = msg->cap_count;
    for (uint8_t i = 0; i < msg->cap_count; i++) {
        ch->qcaps[at][i] = attach[i];
        finte_node_ref(attach[i].handle);
    }
    ch->tail = (uint16_t)((ch->tail + 1u) % ch->capacity);
    ch->count++;
    ch->sent++;
    finte_core.stats.messages_sent++;
    f->stats.messages_sent++;

    if (ch->wait_recv) {
        fthread_t *w = wait_pop(&ch->wait_recv);
        if (w) {
            finte_sched_wake_thread(w);
        }
    }
    return finte_ret_ok(0);
}

fret_t finte_chan_recv(fflow_t *f, uint16_t cap, fmsg_t *out, uint32_t flags)
{
    if (!f || !out) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    fcap_t c;
    int rc = finte_cap_check(f, cap, FINTE_R_RECV, &c);
    if (rc < 0) {
        return finte_ret(rc, 0);
    }
    fnode_t *n = finte_node_get(c.handle);
    fendpoint_t *ep = NULL;
    fchan_t *ch = channel_from_node(n, &ep);
    if (!ch) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }

    for (;;) {
        if (f->abort) {
            return finte_ret(FINTE_ERR_STATE, 0);
        }
        if (ch->count > 0) {
            break;
        }
        if (ch->closed || endpoint_recv_blocked(ep)) {
            return finte_ret(FINTE_ERR_EOF, 0);
        }
        if (flags & FINTE_MSG_NONBLOCK) {
            return finte_ret(FINTE_ERR_AGAIN, 0);
        }
        finte_flow_block(f, ch, 0);
    }

    uint16_t at = ch->head;
    uint8_t ncap = ch->qcap_count[at];
    if (finte_cap_free_slots(f) < (int)ncap) {
        return finte_ret(FINTE_ERR_NOMEM, 0);
    }

    finte_memcpy(out, &ch->ring[at], sizeof(*out));
    out->cap_count = ncap;
    for (uint8_t i = 0; i < ncap; i++) {
        int slot = finte_cap_install_cap(f, &ch->qcaps[at][i]);
        if (slot < 0) {
            for (uint8_t j = 0; j < i; j++) {
                finte_cap_drop_index(f, out->caps[j]);
            }
            return finte_ret(FINTE_ERR_NOMEM, 0);
        }
        out->caps[i] = (uint16_t)slot;
        finte_node_unref(ch->qcaps[at][i].handle);
        ch->qcaps[at][i].handle = FINTE_HANDLE_NONE;
    }
    ch->qcap_count[at] = 0;
    ch->count--;
    ch->head = (uint16_t)((ch->head + 1u) % ch->capacity);
    ch->received++;
    finte_core.stats.messages_received++;
    f->stats.messages_received++;

    if (ch->wait_send) {
        fthread_t *w = wait_pop(&ch->wait_send);
        if (w) {
            finte_sched_wake_thread(w);
        }
    }
    return finte_ret_ok(0);
}

void finte_chan_close_by_handle(fhandle_t h)
{
    fnode_t *n = finte_node_get(h);
    if (!n) {
        return;
    }
    if (n->type == FINTE_NODE_ENDPOINT) {
        fendpoint_t *ep = endpoint_by_handle(h);
        if (ep) {
            endpoint_close_internal(ep, 1);
        }
        return;
    }
    if (n->type != FINTE_NODE_CHANNEL || n->index >= FINTE_MAX_CHANNELS) {
        return;
    }
    fchan_t *ch = &finte_core.channels[n->index];
    if (!ch->in_use) {
        return;
    }
    ch->closed = 1;
    chan_wake_all(ch);
}

fret_t finte_chan_close(fflow_t *f, uint16_t cap)
{
    if (!f) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    fcap_t c;
    int rc = finte_cap_check(f, cap, FINTE_R_CONTROL, &c);
    if (rc < 0) {
        return finte_ret(rc, 0);
    }
    fnode_t *n = finte_node_get(c.handle);
    if (!n) {
        return finte_ret(FINTE_ERR_NOENT, 0);
    }
    if (n->type == FINTE_NODE_ENDPOINT) {
        fendpoint_t *ep = endpoint_by_handle(c.handle);
        if (!ep) {
            return finte_ret(FINTE_ERR_NOENT, 0);
        }
        endpoint_close_internal(ep, 0);
        return finte_ret_ok(0);
    }
    if (n->type != FINTE_NODE_CHANNEL) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }
    finte_chan_close_by_handle(c.handle);
    return finte_ret_ok(0);
}

fret_t finte_chan_info_cap(fflow_t *f, uint16_t cap, fchan_info_t *out)
{
    if (!out) {
        return finte_ret(FINTE_ERR_INVAL, 0);
    }
    fcap_t c;
    int rc = finte_cap_check(f, cap, 0, &c);
    if (rc < 0) {
        return finte_ret(rc, 0);
    }
    fnode_t *n = finte_node_get(c.handle);
    fendpoint_t *ep = NULL;
    fchan_t *ch = channel_from_node(n, &ep);
    if (!ch) {
        return finte_ret(FINTE_ERR_TYPE, 0);
    }
    finte_memset(out, 0, sizeof(*out));
    out->handle = c.handle;
    out->capacity = ch->capacity;
    out->count = ch->count;
    out->closed = (uint32_t)(ch->closed || (ep && ep->closed));
    if (ep) {
        out->flags |= FCHAN_INFO_ENDPOINT;
        if (ep->peer_closed) {
            out->flags |= FCHAN_INFO_PEER_CLOSED;
        }
        if (ep->peer_dead) {
            out->flags |= FCHAN_INFO_PEER_DEAD;
        }
    }
    out->sent = ch->sent;
    out->received = ch->received;
    for (fthread_t *w = ch->wait_send; w; w = w->wait_next) {
        out->waiting_send++;
    }
    for (fthread_t *w = ch->wait_recv; w; w = w->wait_next) {
        out->waiting_recv++;
    }
    finte_strlcpy(out->name, ch->name, sizeof(out->name));
    return finte_ret_ok(0);
}
