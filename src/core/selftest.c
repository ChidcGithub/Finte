#include "finte/finte.h"
#include "finte/lockdep.h"
#include "finte/selftest.h"

static int st_verbose;
static int st_checks;
static int st_fails;
static char st_failed_section[FINTE_NAME_MAX];

static int st_noop_count;
static uint64_t st_sum;
static int st_yields;
static int st_target_done;
static int st_wait_done;

static void st_print(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = finte_vformat(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        hal_console_write(buf, (size_t)n);
    }
}

static void st_check(int ok, const char *expr, int line)
{
    st_checks++;
    if (!ok) {
        st_fails++;
        if (st_verbose < 2) {
            st_print("[post]   FAIL line %d: %s\n", line, expr);
        }
    }
    if (st_verbose >= 2) {
        char text[96];
        int n = finte_format(text, sizeof(text), "#%03d %s: ", st_checks,
                             ok ? "ok" : "FAIL");
        if (n < 0) {
            n = 0;
        }
        if (n > (int)sizeof(text) - 48) {
            n = (int)sizeof(text) - 48;
        }
        size_t used = (size_t)n;
        size_t elen = finte_strlen(expr);
        /* Leave room for the timestamp prefix (15 chars) on an 80-column
         * console, so each check stays on one physical line. */
        size_t avail = used < 64 ? 64 - used : 0;
        if (elen > avail) {
            size_t keep = avail > 3 ? avail - 3 : 0;
            finte_memcpy(text + used, expr, keep);
            used += keep;
            text[used++] = '.';
            text[used++] = '.';
        } else {
            finte_memcpy(text + used, expr, elen);
            used += elen;
        }
        text[used++] = '\n';
        text[used] = '\0';
        hal_console_write(text, used);
    }
}

#define ST(cond) st_check(!!(cond), #cond, __LINE__)

static void st_run(const char *name, void (*fn)(void))
{
    finte_reset();
    if (st_verbose >= 2) {
        st_print("[post] %s\n", name);
    }
    int c0 = st_checks;
    int f0 = st_fails;
    fn();
    int checks = st_checks - c0;
    int fails = st_fails - f0;
    if (fails && st_failed_section[0] == '\0') {
        finte_strlcpy(st_failed_section, name, sizeof(st_failed_section));
    }
    if (st_verbose >= 1) {
        st_print("[post] %s: %s (%d checks, %d failures)\n", name,
                 fails ? "FAIL" : "ok", checks, fails);
    }
}

static void st_noop(fflow_t *f)
{
    (void)f;
    st_noop_count++;
}

static void st_produce(fflow_t *f)
{
    for (uint64_t i = 0; i < 5; i++) {
        fx_send(f, 0, 1, &i, sizeof(i));
    }
}

static void st_consume(fflow_t *f)
{
    for (int i = 0; i < 5; i++) {
        fmsg_t m;
        if (finte_failed(fx_recv(f, 0, &m))) {
            return;
        }
        uint64_t v = 0;
        finte_memcpy(&v, m.data, sizeof(v));
        st_sum += v;
    }
}

static void st_yielder(fflow_t *f)
{
    for (int i = 0; i < 3; i++) {
        st_yields++;
        fx_yield(f);
    }
}

static void st_target(fflow_t *f)
{
    fx_yield(f);
    fx_yield(f);
    st_target_done = 1;
}

static void st_waiter(fflow_t *f)
{
    fx_flow_wait(f, 0);
    st_wait_done = 1;
}

static void st_blocked(fflow_t *f)
{
    fmsg_t m;
    fx_recv(f, 0, &m);
}

static const fprogram_t st_p_noop = { "st-noop", st_noop, 4096 };
static const fprogram_t st_p_produce = { "st-produce", st_produce, 4096 };
static const fprogram_t st_p_consume = { "st-consume", st_consume, 4096 };
static const fprogram_t st_p_yielder = { "st-yielder", st_yielder, 24 };
static const fprogram_t st_p_target = { "st-target", st_target, 4096 };
static const fprogram_t st_p_waiter = { "st-waiter", st_waiter, 4096 };
static const fprogram_t st_p_blocked = { "st-blocked", st_blocked, 1024 };

static void st_objects(void)
{
    fhandle_t ch = finte_channel_create("st-ch", 4);
    ST(ch != FINTE_HANDLE_NONE);
    ST(finte_node_type(ch) == FINTE_NODE_CHANNEL);

    fflow_t *holder = finte_flow_lookup(
        finte_flow_create("st-holder", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(holder != NULL);
    if (!holder) {
        return;
    }
    int cap = finte_cap_install(holder, ch, FINTE_R_SEND | FINTE_R_RECV);
    ST(cap == 0);
    ST(finte_node_refs(ch) >= 1);
    ST(finte_cap_drop_index(holder, (uint16_t)cap) == 0);
    ST(finte_node_type(ch) == FINTE_NODE_FREE);

    fhandle_t ch2 = finte_channel_create("st-ch2", 4);
    ST(ch2 != FINTE_HANDLE_NONE);
    ST(ch2 != ch);
    ST(finte_node_type(ch) == FINTE_NODE_FREE);

    fhandle_t ar = finte_arena_create("st-arena", 64 * 1024);
    fhandle_t file = finte_file_create("st-file", "abc", 3);
    fhandle_t dir = finte_dir_create("/");
    ST(ar != FINTE_HANDLE_NONE);
    ST(file != FINTE_HANDLE_NONE);
    ST(dir != FINTE_HANDLE_NONE);
    ST(finte_node_type(ar) == FINTE_NODE_ARENA);
    ST(finte_node_type(file) == FINTE_NODE_FILE);
    ST(finte_node_type(dir) == FINTE_NODE_DIR);
    if (file && dir) {
        ST(finte_dir_add(dir, "st-file", file).status == FINTE_OK);
        ST(finte_node_refs(file) >= 1);
    }

    char norm[64];
    ST(finte_path_normalize("/mnt/data", "file.txt", norm,
                            sizeof(norm)) == 0);
    ST(finte_strcmp(norm, "/mnt/data/file.txt") == 0);
    ST(finte_path_normalize("/mnt/data", "../escape", norm,
                            sizeof(norm)) != 0);
    ST(finte_path_normalize("/", "./a//b", norm, sizeof(norm)) == 0);
    ST(finte_strcmp(norm, "/a/b") == 0);
    ST(finte_path_is_canonical("/a/b") == 1);
    ST(finte_path_is_canonical("/a/../b") == 0);
    ST(finte_path_is_canonical("//a") == 0);

    fflow_t *vf = finte_flow_lookup(
        finte_flow_create("st-pathns", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(vf != NULL);
    if (vf) {
        fhandle_t ns1 = finte_namespace_create_at("st-alias-a", "/alpha");
        fhandle_t ns2 = finte_namespace_create_at("st-alias-b", "/beta");
        int c1 = finte_cap_install(vf, ns1, FINTE_R_READ);
        ST(c1 == 0);
        ST(finte_path_resolve_cap(vf, (uint16_t)c1, FINTE_R_READ, "item",
                                  norm, sizeof(norm)) == 0 &&
           finte_strcmp(norm, "/alpha/item") == 0);
        ST(finte_cap_drop_index(vf, (uint16_t)c1) == 0);
        int c2 = finte_cap_install(vf, ns2, FINTE_R_READ);
        ST(c2 == 0);
        ST(finte_path_resolve_cap(vf, (uint16_t)c2, FINTE_R_READ, "item",
                                  norm, sizeof(norm)) == 0 &&
           finte_strcmp(norm, "/beta/item") == 0);
        ST(finte_cap_drop_index(vf, (uint16_t)c2) == 0);
        ST(finte_path_resolve_cap(vf, (uint16_t)c2, FINTE_R_READ, "item",
                                  norm, sizeof(norm)) != 0);
    }

    /* Writable namespace views and mutation primitives on the bounded
     * in-memory ramfs used by the user-space filesystem service. */
    ST(finte_disk_mount("ramfs", "/st-ramfs", "ramfs") == 0);
    fflow_t *wf = finte_flow_lookup(
        finte_flow_create("st-fs-svc", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(wf != NULL);
    if (wf) {
        fhandle_t rw_ns = finte_namespace_create_at("st-fs-rw", "/st-ramfs");
        fhandle_t ro_ns = finte_namespace_create_at("st-fs-ro", "/st-ramfs");
        int rwc = finte_cap_install(wf, rw_ns,
                                    FINTE_R_READ | FINTE_R_WRITE);
        int roc = finte_cap_install(wf, ro_ns, FINTE_R_READ);
        ST(rwc >= 0 && roc >= 0);
        int deny_slot = -1;
        ST(finte_path_service_open(wf, (uint16_t)roc, "/st-ramfs/deny",
                                   FINTE_OPEN_WRITE | FINTE_OPEN_CREATE |
                                       FINTE_OPEN_TRUNC,
                                   &deny_slot) < 0);
        int wslot = -1;
        ST(finte_path_service_open(wf, (uint16_t)rwc, "/st-ramfs/item",
                                   FINTE_OPEN_WRITE | FINTE_OPEN_CREATE |
                                       FINTE_OPEN_TRUNC,
                                   &wslot) == 0);
        fcap_t wc;
        ST(wslot >= 0 &&
           finte_cap_check(wf, (uint16_t)wslot, 0, &wc) == 0);
        if (wslot >= 0) {
            ST(finte_file_handle_write(wc.handle, "ok", 2) == 2);
        }
        fdfs_stat_t bst;
        ST(finte_path_service_stat(wf, (uint16_t)rwc, "/st-ramfs/item",
                                   &bst) == 0 &&
           bst.size == 2);
        ST(finte_path_service_rename(wf, (uint16_t)rwc, "/st-ramfs/item",
                                     "/st-ramfs/moved") == 0);
        ST(finte_path_service_stat(wf, (uint16_t)rwc, "/st-ramfs/moved",
                                   &bst) == 0);
        ST(finte_path_service_unlink(wf, (uint16_t)rwc,
                                     "/st-ramfs/moved") == 0);
        ST(finte_path_service_stat(wf, (uint16_t)rwc, "/st-ramfs/moved",
                                   &bst) != 0);
        if (wslot >= 0) {
            (void)finte_cap_drop_index(wf, (uint16_t)wslot);
        }
        (void)finte_cap_drop_index(wf, (uint16_t)rwc);
        (void)finte_cap_drop_index(wf, (uint16_t)roc);
    }
    ST(finte_disk_umount("/st-ramfs") == 0);

    ffile_t *vf_file = NULL;
    for (uint32_t i = 0; i < FINTE_MAX_FILES; i++) {
        if (!finte_core.files[i].in_use) {
            vf_file = &finte_core.files[i];
            break;
        }
    }
    ST(vf_file != NULL);
    if (vf_file) {
        finte_memset(vf_file, 0, sizeof(*vf_file));
        vf_file->in_use = 1;
        vf_file->backend = 1;
        vf_file->rights = FINTE_R_READ;
        finte_strlcpy(vf_file->path, "/mnt/replace-old",
                      sizeof(vf_file->path));
        finte_file_notify_rename("/mnt/replace-old", "/mnt/replace-new");
        ST(finte_strcmp(vf_file->path, "/mnt/replace-new") == 0);
        finte_file_notify_unlink("/mnt/replace-old");
        ST(vf_file->deleted == 0);
        finte_file_notify_rename("/mnt/replace-new", "/mnt/replace-final");
        ST(finte_strcmp(vf_file->path, "/mnt/replace-final") == 0);
        finte_file_notify_unlink("/mnt/replace-final");
        ST(vf_file->deleted == 1);
        finte_memset(vf_file, 0, sizeof(*vf_file));
    }

    fhandle_t dm = finte_device_manager_handle();
    ST(finte_handle_valid(dm));
    uint32_t dcount = finte_device_count();
    int dreg = finte_device_register("st-dev0", 0x1111, 0x2222, 0, 3, 0,
                                     0x10000000ull, 0x1000, 9, 2);
    ST(dreg >= 0);
    ST(finte_device_count() == dcount + 1);
    int found = 0;
    for (uint32_t i = 0; i < finte_device_count(); i++) {
        fdevice_info_t info;
        if (finte_device_info_get(i, &info) == 0 &&
            finte_strcmp(info.name, "st-dev0") == 0 &&
            info.irq == 9 && info.dma_max_pages == 2 &&
            info.state == FINTE_DEVICE_DISCOVERED) {
            found = 1;
        }
    }
    ST(found == 1);
    ST(finte_device_register("st-bad", 1, 2, 0, 0, 0, 0x1000, 0, 0,
                             1) < 0);
}

static void st_caps(void)
{
    fhandle_t console = finte_console_create("st-console");
    fflow_t *sender = finte_flow_lookup(
        finte_flow_create("st-sender", NULL, 1024, FINTE_PERSONA_NATIVE));
    fflow_t *receiver = finte_flow_lookup(
        finte_flow_create("st-receiver", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(console != FINTE_HANDLE_NONE);
    ST(sender != NULL);
    ST(receiver != NULL);
    if (!sender || !receiver) {
        return;
    }

    int rd = finte_cap_install(sender, console, FINTE_R_READ);
    int wr = finte_cap_install(sender, console, FINTE_R_WRITE);
    ST(rd == 0);
    ST(wr == 1);
    ST(fx_console_write(sender, (uint16_t)rd, "", 0).status == FINTE_ERR_PERM);
    ST(fx_console_write(sender, (uint16_t)wr, "", 0).status == FINTE_OK);

    fcap_info_t info;
    ST(fx_cap_info(sender, (uint16_t)wr, &info).status == FINTE_OK);
    ST(info.type == FINTE_NODE_CONSOLE);
    ST(info.rights == FINTE_R_WRITE);

    int flow_cap = finte_cap_install(sender, receiver->self,
                                     FINTE_R_GRANT | FINTE_R_CONTROL);
    ST(flow_cap >= 0);
    ST(fx_cap_grant(sender, (uint16_t)flow_cap, (uint16_t)rd,
                    FINTE_R_READ).status == FINTE_OK);
    fthread_t *rx_thread = finte_cap_target_thread(receiver);
    ST(rx_thread && rx_thread->caps[0].rights == FINTE_R_READ);
    ST(fx_console_write(receiver, 0, "", 0).status == FINTE_ERR_PERM);
    ST(fx_cap_grant(sender, (uint16_t)flow_cap, (uint16_t)rd,
                    FINTE_R_READ | FINTE_R_WRITE).status == FINTE_ERR_PERM);
    ST(fx_cap_dup(sender, (uint16_t)wr, FINTE_R_WRITE).status >= 0);
}

static void st_channels(void)
{
    fhandle_t ch = finte_channel_create("st-fifo", 4);
    fflow_t *tx = finte_flow_lookup(
        finte_flow_create("st-tx", NULL, 1024, FINTE_PERSONA_NATIVE));
    fflow_t *rx = finte_flow_lookup(
        finte_flow_create("st-rx", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(ch != FINTE_HANDLE_NONE);
    ST(tx != NULL);
    ST(rx != NULL);
    if (!ch || !tx || !rx) {
        return;
    }
    ST(finte_cap_install(tx, ch, FINTE_R_SEND) == 0);
    ST(finte_cap_install(rx, ch, FINTE_R_RECV) == 0);

    uint32_t v = 7;
    ST(fx_try_send(tx, 0, 7, &v, sizeof(v)).status == FINTE_OK);
    fmsg_t m;
    ST(fx_try_recv(rx, 0, &m).status == FINTE_OK);
    ST(m.tag == 7);
    ST(fx_try_recv(rx, 0, &m).status == FINTE_ERR_AGAIN);

    for (uint32_t i = 0; i < 4; i++) {
        ST(fx_try_send(tx, 0, i, &i, sizeof(i)).status == FINTE_OK);
    }
    ST(fx_try_send(tx, 0, 99, &v, sizeof(v)).status == FINTE_ERR_AGAIN);
    for (uint32_t i = 0; i < 4; i++) {
        ST(fx_try_recv(rx, 0, &m).status == FINTE_OK);
    }

    fhandle_t file = finte_file_create("st-cap-file", "CAP", 3);
    ST(file != FINTE_HANDLE_NONE);
    int file_cap = finte_cap_install(tx, file,
                                     FINTE_R_READ | FINTE_R_GRANT);
    ST(file_cap >= 0);
    fmsg_t cm;
    finte_memset(&cm, 0, sizeof(cm));
    cm.tag = 0xCAFE;
    cm.cap_count = 1;
    cm.caps[0] = (uint16_t)file_cap;
    ST(fx_send_msg(tx, 0, &cm, 0).status == FINTE_OK);
    ST(fx_recv_msg(rx, 0, &cm, 0).status == FINTE_OK);
    ST(cm.cap_count == 1);
    char tmp[4];
    finte_memset(tmp, 0, sizeof(tmp));
    ST(fx_file_read(rx, cm.caps[0], 0, tmp, 3).status == FINTE_OK);
    ST(finte_memcmp(tmp, "CAP", 3) == 0);

    fhandle_t chc = finte_channel_create("st-close", 4);
    fflow_t *cf = finte_flow_lookup(
        finte_flow_create("st-close-owner", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(chc != FINTE_HANDLE_NONE);
    ST(cf != NULL);
    if (cf) {
        ST(finte_cap_install(cf, chc, FINTE_R_SEND | FINTE_R_RECV |
                                         FINTE_R_CONTROL) == 0);
        uint32_t cv = 1;
        ST(fx_try_send(cf, 0, 1, &cv, sizeof(cv)).status == FINTE_OK);
        ST(fx_try_send(cf, 0, 2, &cv, sizeof(cv)).status == FINTE_OK);
        fchan_info_t ci;
        ST(fx_chan_info(cf, 0, &ci).status == FINTE_OK);
        ST(ci.closed == 0);
        ST(fx_chan_close(cf, 0).status == FINTE_OK);
        ST(fx_chan_info(cf, 0, &ci).status == FINTE_OK);
        ST(ci.closed == 1);
        fmsg_t cm2;
        ST(fx_try_recv(cf, 0, &cm2).status == FINTE_OK);
        ST(fx_try_recv(cf, 0, &cm2).status == FINTE_OK);
        ST(fx_try_recv(cf, 0, &cm2).status == FINTE_ERR_EOF);
        ST(fx_try_send(cf, 0, 3, &cv, sizeof(cv)).status == FINTE_ERR_STATE);
    }

    fhandle_t ea = FINTE_HANDLE_NONE;
    fhandle_t eb = FINTE_HANDLE_NONE;
    ST(finte_endpoint_create_pair("st-ep", 2, &ea, &eb) == 0);
    fflow_t *efa = finte_flow_lookup(
        finte_flow_create("st-ep-a", NULL, 1024, FINTE_PERSONA_NATIVE));
    fflow_t *efb = finte_flow_lookup(
        finte_flow_create("st-ep-b", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(ea && eb && efa && efb);
    if (ea && eb && efa && efb) {
        ST(finte_cap_install(efa, ea, FINTE_R_SEND | FINTE_R_RECV |
                                        FINTE_R_CONTROL) == 0);
        ST(finte_cap_install(efb, eb, FINTE_R_SEND | FINTE_R_RECV |
                                        FINTE_R_CONTROL) == 0);
        ST(fx_send(efa, 0, 21, "e", 1).status == FINTE_OK);
        fmsg_t em;
        ST(fx_try_recv(efb, 0, &em).status == FINTE_OK);
        ST(em.tag == 21);
        ST(fx_chan_close(efa, 0).status == FINTE_OK);
        fchan_info_t ei;
        ST(fx_chan_info(efb, 0, &ei).status == FINTE_OK);
        ST((ei.flags & FCHAN_INFO_ENDPOINT) != 0);
        ST((ei.flags & FCHAN_INFO_PEER_CLOSED) != 0);
        ST(fx_try_send(efb, 0, 22, "x", 1).status == FINTE_ERR_STATE);
        ST(fx_try_recv(efb, 0, &em).status == FINTE_ERR_EOF);
        ST(fx_cap_drop(efa, 0).status == FINTE_OK);
        ST(fx_cap_drop(efb, 0).status == FINTE_OK);
    }

    fhandle_t da = FINTE_HANDLE_NONE;
    fhandle_t db = FINTE_HANDLE_NONE;
    ST(finte_endpoint_create_pair("st-epd", 2, &da, &db) == 0);
    fflow_t *dfa = finte_flow_lookup(
        finte_flow_create("st-epd-a", NULL, 1024, FINTE_PERSONA_NATIVE));
    fflow_t *dfb = finte_flow_lookup(
        finte_flow_create("st-epd-b", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(da && db && dfa && dfb);
    if (da && db && dfa && dfb) {
        ST(finte_cap_install(dfa, da, FINTE_R_SEND | FINTE_R_RECV) == 0);
        ST(finte_cap_install(dfb, db, FINTE_R_SEND | FINTE_R_RECV) == 0);
        ST(fx_cap_drop(dfb, 0).status == FINTE_OK);
        fchan_info_t di;
        ST(fx_chan_info(dfa, 0, &di).status == FINTE_OK);
        ST((di.flags & FCHAN_INFO_PEER_DEAD) != 0);
        ST(fx_try_send(dfa, 0, 23, "x", 1).status == FINTE_ERR_STATE);
        ST(fx_cap_drop(dfa, 0).status == FINTE_OK);
    }

    fhandle_t ch2 = finte_channel_create("st-block", 2);
    fflow_t *p = finte_flow_lookup(
        finte_flow_create("st-p", &st_p_produce, 4096, FINTE_PERSONA_NATIVE));
    fflow_t *c = finte_flow_lookup(
        finte_flow_create("st-c", &st_p_consume, 4096, FINTE_PERSONA_NATIVE));
    ST(ch2 != FINTE_HANDLE_NONE);
    ST(p != NULL);
    ST(c != NULL);
    if (p && c) {
        ST(finte_cap_install(p, ch2, FINTE_R_SEND) == 0);
        ST(finte_cap_install(c, ch2, FINTE_R_RECV) == 0);
        st_sum = 0;
        ST(finte_flow_start(finte_flow_handle(p)).status == FINTE_OK);
        ST(finte_flow_start(finte_flow_handle(c)).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_sum == 10);
    }
}

static void st_arena(void)
{
    fhandle_t ar = finte_arena_create("st-arena2", 4096);
    fflow_t *f = finte_flow_lookup(
        finte_flow_create("st-arena-user", NULL, 1024, FINTE_PERSONA_NATIVE));
    ST(ar != FINTE_HANDLE_NONE);
    ST(f != NULL);
    if (!ar || !f) {
        return;
    }
    int cap = finte_cap_install(f, ar, FINTE_R_WRITE);
    ST(cap == 0);

    uint64_t o1 = 0;
    uint64_t o2 = 0;
    uint64_t o3 = 0;
    ST(fx_arena_alloc(f, 0, 100, 16, &o1).status == FINTE_OK);
    ST(fx_arena_alloc(f, 0, 200, 16, &o2).status == FINTE_OK);
    ST(o2 > o1);
    fnode_t *n = finte_node_get(ar);
    ST(n != NULL);
    if (n) {
        farena_t *a = &finte_core.arenas[n->index];
        ST(a->live_bytes >= 300);
        *(uint64_t *)(a->base + o1) = 0x12345678u;
        ST(*(uint64_t *)(a->base + o1) == 0x12345678u);
        ST(fx_arena_free(f, 0, o1).status == FINTE_OK);
        ST(fx_arena_free(f, 0, o2).status == FINTE_OK);
        ST(a->live_bytes == 0);
        ST(fx_arena_free(f, 0, o1).status == FINTE_ERR_INVAL);
        ST(fx_arena_alloc(f, 0, 4000, 16, &o3).status == FINTE_OK);
        ST(fx_arena_free(f, 0, o3).status == FINTE_OK);
    }
    ST(fx_arena_alloc(f, 0, 5000, 16, &o3).status == FINTE_ERR_NOMEM);
    ST(fx_arena_alloc(f, 0, 64, 32, &o3).status == FINTE_ERR_INVAL);
}

static void st_scheduler(void)
{
    st_noop_count = 0;
    for (int i = 0; i < 4; i++) {
        fhandle_t h = finte_flow_create("st-run", &st_p_noop, 4096,
                                        FINTE_PERSONA_NATIVE);
        ST(h != FINTE_HANDLE_NONE);
        ST(finte_flow_start(h).status == FINTE_OK);
    }
    finte_run();
    ST(finte_run_status() == FINTE_OK);
    ST(st_noop_count == 4);

    st_yields = 0;
    fhandle_t yh = finte_flow_create("st-yield", &st_p_yielder, 24,
                                     FINTE_PERSONA_NATIVE);
    ST(yh != FINTE_HANDLE_NONE);
    ST(finte_flow_start(yh).status == FINTE_OK);
    finte_run();
    ST(finte_run_status() == FINTE_OK);
    ST(st_yields == 3);
    ST(finte_get_stats().epochs >= 1);

    st_target_done = 0;
    st_wait_done = 0;
    fhandle_t th = finte_flow_create("st-target", &st_p_target, 4096,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *target = finte_flow_lookup(th);
    fhandle_t wh = finte_flow_create("st-waiter", &st_p_waiter, 4096,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *waiter = finte_flow_lookup(wh);
    ST(target != NULL);
    ST(waiter != NULL);
    if (target && waiter) {
        ST(finte_cap_install(waiter, target->self, FINTE_R_CONTROL) == 0);
        ST(finte_flow_start(th).status == FINTE_OK);
        ST(finte_flow_start(wh).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_target_done == 1);
        ST(st_wait_done == 1);
    }

    fhandle_t ch = finte_channel_create("st-empty", 2);
    fhandle_t bh = finte_flow_create("st-blocked", &st_p_blocked, 1024,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *b = finte_flow_lookup(bh);
    ST(ch != FINTE_HANDLE_NONE);
    ST(b != NULL);
    if (b) {
        ST(finte_cap_install(b, ch, FINTE_R_RECV) == 0);
        ST(finte_flow_start(bh).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_ERR_DEADLOCK);
        ST(finte_get_stats().deadlocks >= 1);
    }
}

static void st_persona(void)
{
    static const char text[] = "hello";
    fhandle_t console = finte_console_create("st-console");
    fhandle_t dir = finte_dir_create("/");
    fhandle_t file = finte_file_create("hello.txt", text, sizeof(text) - 1);
    fhandle_t arena = finte_arena_create("st-heap", 2 * 1024 * 1024);
    ST(console != FINTE_HANDLE_NONE);
    ST(dir != FINTE_HANDLE_NONE);
    ST(file != FINTE_HANDLE_NONE);
    ST(arena != FINTE_HANDLE_NONE);
    ST(finte_dir_add(dir, "hello.txt", file).status == FINTE_OK);

    fflow_t *g = finte_flow_lookup(
        finte_flow_create("st-guest", NULL, 4096, FINTE_PERSONA_LINUX));
    ST(g != NULL);
    if (!g) {
        return;
    }
    int cc = finte_cap_install(g, console, FINTE_R_WRITE | FINTE_R_READ);
    int dc = finte_cap_install(g, dir, FINTE_R_READ);
    int ac = finte_cap_install(g, arena, FINTE_R_WRITE);
    ST(cc == 0);
    ST(dc == 1);
    ST(ac == 2);
    ST(finte_linux_bootstrap(g, (uint16_t)cc, (uint16_t)dc,
                             (uint16_t)ac).status == FINTE_OK);

    uint64_t args[6] = { (uint64_t)(int64_t)FINTE_AT_FDCWD,
                         (uint64_t)(uintptr_t)"/hello.txt",
                         FINTE_O_RDONLY, 0, 0, 0 };
    int64_t fd = finte_linux_call(g, FINTE_NR_openat, args);
    ST(fd == 3);

    char buf[16];
    finte_memset(buf, 0, sizeof(buf));
    uint64_t rargs[6] = { (uint64_t)fd, (uint64_t)(uintptr_t)buf,
                          sizeof(buf) - 1, 0, 0, 0 };
    int64_t n = finte_linux_call(g, FINTE_NR_read, rargs);
    ST(n == (int64_t)(sizeof(text) - 1));
    ST(finte_memcmp(buf, text, sizeof(text) - 1) == 0);

    flinux_utsname_t u;
    uint64_t uargs[6] = { (uint64_t)(uintptr_t)&u, 0, 0, 0, 0, 0 };
    ST(finte_linux_call(g, FINTE_NR_uname, uargs) == 0);
    ST(finte_strcmp(u.sysname, "Linux") == 0);
    ST(finte_strcmp(u.machine, FINTE_ARCH_NAME) == 0);

    uint64_t margs[6] = { 0, 4096, FINTE_PROT_READ | FINTE_PROT_WRITE,
                          FINTE_MAP_PRIVATE | FINTE_MAP_ANONYMOUS,
                          (uint64_t)-1, 0 };
    int64_t addr = finte_linux_call(g, FINTE_NR_mmap, margs);
    ST(addr > 0);
    if (addr > 0) {
        char *mem = (char *)(uintptr_t)addr;
        finte_memcpy(mem, "ok", 2);
        ST(mem[0] == 'o' && mem[1] == 'k');
    }
    ST(finte_linux_call(g, FINTE_NR_getpid, NULL) == (int64_t)g->slot + 1);
}

/* ---- Flow execution model ---- */

static void st_lc_noop_entry(fflow_t *f, void *arg)
{
    (void)f;
    (void)arg;
}

static void st_lc_noop(fflow_t *f)
{
    (void)f;
}

static void st_lc_spin_entry(fflow_t *f, void *arg)
{
    (void)arg;
    for (;;) {
        fx_yield(f);
    }
}

static void st_lc_spin(fflow_t *f)
{
    st_lc_spin_entry(f, NULL);
}

static const fprogram_t st_p_lc = { "st-lc", st_lc_noop, 64 };
static const fprogram_t st_p_lc_spin = { "st-lc-spin", st_lc_spin, 4096 };

static void st_flow_lifecycle(void)
{
    ST(finte_flow_create_mode("st-lc-bad", &st_p_lc, 64,
                              FINTE_PERSONA_NATIVE, 9) ==
       FINTE_HANDLE_NONE);
    fflow_t *holder = finte_flow_lookup(
        finte_flow_create("st-lc-holder", NULL, 1024,
                          FINTE_PERSONA_NATIVE));
    fhandle_t h = finte_flow_create_mode("st-lc", &st_p_lc_spin, 4096,
                                         FINTE_PERSONA_NATIVE,
                                         FINTE_FLOW_MODE_SERIAL);
    fflow_t *f = finte_flow_lookup(h);
    ST(holder != NULL);
    ST(h != FINTE_HANDLE_NONE);
    ST(f != NULL);
    if (!holder || !f) {
        return;
    }
    ST(finte_cap_install(holder, h, FINTE_R_CONTROL) >= 0);
    ST(f->state == FINTE_FLOW_CREATED);
    ST(f->mode == FINTE_FLOW_MODE_SERIAL);
    ST(f->thread_count == 1);
    ST(f->thread && f->thread->state == FINTE_THREAD_CREATED);
    ST(!finte_flow_alive(h));

    ST(finte_flow_start(FINTE_HANDLE_NONE).status == FINTE_ERR_NOENT);
    ST(finte_flow_suspend(FINTE_HANDLE_NONE).status == FINTE_ERR_NOENT);
    ST(finte_flow_resume(FINTE_HANDLE_NONE).status == FINTE_ERR_NOENT);
    ST(finte_flow_terminate(FINTE_HANDLE_NONE, 1).status ==
       FINTE_ERR_NOENT);

    ST(finte_flow_suspend(h).status == FINTE_OK);
    ST(f->state == FINTE_FLOW_SUSPENDED && f->suspended);
    ST(finte_flow_suspend(h).status == FINTE_ERR_STATE);
    ST(finte_flow_resume(h).status == FINTE_OK);
    ST(f->state == FINTE_FLOW_CREATED && !f->suspended);
    ST(finte_flow_resume(h).status == FINTE_ERR_STATE);

    ST(finte_flow_thread_create(h, "bad", NULL, NULL, 0, 0, NULL).status ==
       FINTE_ERR_INVAL);
    uint32_t id = 0;
    ST(finte_flow_thread_create(h, "w", st_lc_spin_entry, NULL, 0, 0,
                                &id).status == FINTE_OK);
    ST(id == 2 && f->thread_count == 2);
    for (uint32_t i = f->thread_count; i < FINTE_MAX_FLOW_THREADS; i++) {
        ST(finte_flow_thread_create(h, "w", st_lc_spin_entry, NULL, 0, 0,
                                    NULL).status == FINTE_OK);
    }
    ST(f->thread_count == FINTE_MAX_FLOW_THREADS);
    ST(finte_flow_thread_create(h, "w", st_lc_spin_entry, NULL, 0, 0,
                                NULL).status == FINTE_ERR_LIMIT);
    int code = -1;
    ST(finte_flow_thread_join(h, 2, &code).status == FINTE_ERR_STATE);
    ST(finte_flow_thread_join(h, 0, &code).status == FINTE_ERR_NOENT);
    ST(finte_flow_thread_join(h, 99, &code).status == FINTE_ERR_NOENT);

    ST(finte_flow_start(h).status == FINTE_OK);
    ST(f->started && finte_flow_alive(h));
    ST(finte_flow_start(h).status == FINTE_ERR_STATE);
    ST(finte_flow_suspend(h).status == FINTE_OK);
    ST(f->state == FINTE_FLOW_SUSPENDED);
    int all_susp = 1;
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        if (!f->threads[i] ||
            f->threads[i]->state != FINTE_THREAD_SUSPENDED) {
            all_susp = 0;
        }
    }
    ST(all_susp);
    ST(finte_flow_resume(h).status == FINTE_OK);
    ST(!f->suspended);
    ST(finte_flow_terminate(h, 9).status == FINTE_OK);
    ST(f->state == FINTE_FLOW_TERMINATING);
    finte_run();
    ST(f->state == FINTE_FLOW_DEAD && f->exit_code == 9);
    ST(!finte_flow_alive(h));
    ST(finte_flow_start(h).status == FINTE_ERR_STATE);
    ST(finte_flow_suspend(h).status == FINTE_ERR_STATE);
    ST(finte_flow_resume(h).status == FINTE_ERR_STATE);
    ST(finte_flow_terminate(h, 1).status == FINTE_ERR_STATE);
    ST(finte_flow_thread_join(h, 1, &code).status == FINTE_OK && code == 9);
    ST(finte_flow_thread_join(h, 2, &code).status == FINTE_OK && code == 9);
    ST(finte_flow_thread_join(h, 99, &code).status == FINTE_ERR_NOENT);

    fhandle_t ch = finte_channel_create("st-lc-cap", 2);
    fhandle_t h2 = finte_flow_create("st-lc-unstarted", &st_p_lc, 64,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *f2 = finte_flow_lookup(h2);
    ST(ch != FINTE_HANDLE_NONE && h2 != FINTE_HANDLE_NONE && f2);
    if (f2) {
        ST(finte_cap_install(f2, ch, FINTE_R_SEND) == 0);
        ST(finte_flow_thread_create(h2, "w", st_lc_noop_entry, NULL, 0, 0,
                                    NULL).status == FINTE_OK);
        ST(finte_flow_terminate(h2, 7).status == FINTE_OK);
        ST(f2->state == FINTE_FLOW_DEAD && f2->exit_code == 7);
        ST(finte_cap_table_count(f2) == 0 && f2->thread_count == 0);
        ST(f2->thread == NULL);
        ST(finte_node_type(ch) == FINTE_NODE_FREE);
        ST(!finte_flow_alive(h2));
        ST(finte_flow_start(h2).status == FINTE_ERR_STATE);
        ST(finte_flow_suspend(h2).status == FINTE_ERR_STATE);
        ST(finte_flow_resume(h2).status == FINTE_ERR_STATE);
        ST(finte_flow_terminate(h2, 1).status == FINTE_ERR_STATE);
        ST(finte_flow_thread_join(h2, 1, &code).status == FINTE_OK &&
           code == 7);
        ST(finte_flow_thread_join(h2, 2, &code).status == FINTE_OK &&
           code == 7);
    }

    fhandle_t h3 = finte_flow_create("st-lc-susp-start", &st_p_lc, 64,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *f3 = finte_flow_lookup(h3);
    ST(f3 != NULL);
    if (f3) {
        ST(finte_flow_suspend(h3).status == FINTE_OK);
        ST(finte_flow_start(h3).status == FINTE_OK);
        ST(f3->state == FINTE_FLOW_SUSPENDED);
        finte_run();
        ST(f3->state == FINTE_FLOW_SUSPENDED);
        ST(finte_flow_resume(h3).status == FINTE_OK);
        ST(!f3->suspended);
        finte_run();
        ST(f3->state == FINTE_FLOW_DEAD && f3->exit_code == 0);
        ST(!finte_flow_alive(h3));
    }
}

static volatile int st_th_running;
static volatile int st_th_max_running;
static volatile int st_th_violations;
static volatile int st_th_done;
static volatile int st_th_runs;
static volatile int st_th_cap_ok;

struct st_th_arg {
    int serial_check;
    int exit_code;
};

static void st_th_work(fflow_t *f, int serial_check, int exit_code)
{
    for (int i = 0; i < 3; i++) {
        int r = __atomic_add_fetch(&st_th_running, 1, __ATOMIC_SEQ_CST);
        int m = __atomic_load_n(&st_th_max_running, __ATOMIC_SEQ_CST);
        while (r > m &&
               !__atomic_compare_exchange_n(&st_th_max_running, &m, r, 0,
                                            __ATOMIC_SEQ_CST,
                                            __ATOMIC_SEQ_CST)) {
        }
        if (serial_check && r > 1) {
            __atomic_add_fetch(&st_th_violations, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&st_th_runs, 1, __ATOMIC_SEQ_CST);
        if (serial_check) {
            __atomic_sub_fetch(&st_th_running, 1, __ATOMIC_SEQ_CST);
            fx_yield(f);
        } else {
            fx_yield(f);
            __atomic_sub_fetch(&st_th_running, 1, __ATOMIC_SEQ_CST);
        }
    }
    __atomic_add_fetch(&st_th_done, 1, __ATOMIC_SEQ_CST);
    if (exit_code) {
        finte_flow_exit(f, exit_code);
    }
}

static void st_th_entry(fflow_t *f, void *arg)
{
    struct st_th_arg *a = (struct st_th_arg *)arg;
    st_th_work(f, a ? a->serial_check : 0, a ? a->exit_code : 0);
}

static void st_th_primary(fflow_t *f)
{
    st_th_work(f, 0, 0);
}

static const fprogram_t st_p_th_primary = { "st-th-primary", st_th_primary,
                                            4096 };

static fhandle_t st_th_target;
static int st_th_join_status[4];
static int st_th_join_code[4];
static int st_th_self_join;
static int st_th_bad_join;

static void st_th_join_controller(fflow_t *f)
{
    int code = -1;
    fret_t r = finte_flow_thread_join(st_th_target, 1, &code);
    st_th_join_status[0] = r.status;
    st_th_join_code[0] = code;
    r = finte_flow_thread_join(st_th_target, 2, &code);
    st_th_join_status[1] = r.status;
    st_th_join_code[1] = code;
    r = finte_flow_thread_join(st_th_target, 3, &code);
    st_th_join_status[2] = r.status;
    st_th_join_code[2] = code;
    r = finte_flow_thread_join(st_th_target, 2, &code);
    st_th_join_status[3] = r.status;
    st_th_join_code[3] = code;
    st_th_self_join =
        finte_flow_thread_join(finte_flow_handle(f), 1, &code).status;
    st_th_bad_join =
        finte_flow_thread_join(st_th_target, 99, &code).status;
}

static const fprogram_t st_p_th_join = { "st-th-join", st_th_join_controller,
                                         4096 };

static void st_th_cap_prog(fflow_t *f)
{
    char buf[8];
    finte_memset(buf, 0, sizeof(buf));
    if (!finte_failed(fx_file_read(f, 0, 0, buf, 6)) &&
        finte_memcmp(buf, "SHARED", 6) == 0) {
        __atomic_add_fetch(&st_th_cap_ok, 1, __ATOMIC_SEQ_CST);
    }
}

static void st_th_cap_entry(fflow_t *f, void *arg)
{
    (void)arg;
    st_th_cap_prog(f);
}

static const fprogram_t st_p_th_cap = { "st-th-cap", st_th_cap_prog, 4096 };

static volatile int st_fuel_done;

static void st_fuel_prog(fflow_t *f)
{
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    __atomic_add_fetch(&st_fuel_done, 1, __ATOMIC_SEQ_CST);
}

static void st_fuel_entry(fflow_t *f, void *arg)
{
    (void)arg;
    st_fuel_prog(f);
}

static const fprogram_t st_p_fuel = { "st-fuel", st_fuel_prog, 24 };

static void st_flow_threads(void)
{
    st_th_running = 0;
    st_th_max_running = 0;
    st_th_violations = 0;
    st_th_done = 0;
    st_th_runs = 0;
    st_th_self_join = FINTE_OK;
    st_th_bad_join = FINTE_OK;
    for (int i = 0; i < 4; i++) {
        st_th_join_status[i] = -1;
        st_th_join_code[i] = -1;
    }
    fhandle_t th = finte_flow_create_mode("st-serial", NULL, 4096,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_SERIAL);
    fhandle_t ctrl = finte_flow_create("st-th-ctrl", &st_p_th_join, 4096,
                                       FINTE_PERSONA_NATIVE);
    fflow_t *tf = finte_flow_lookup(th);
    fflow_t *cf = finte_flow_lookup(ctrl);
    ST(tf != NULL && cf != NULL);
    if (tf && cf) {
        static struct st_th_arg a0 = { 1, 0 };
        static struct st_th_arg a1 = { 1, 7 };
        ST(finte_cap_install(cf, th, FINTE_R_CONTROL) == 0);
        uint32_t id0 = 0, id1 = 0;
        ST(finte_flow_thread_create(th, "w0", st_th_entry, &a0, 0, 0,
                                    &id0).status == FINTE_OK);
        ST(finte_flow_thread_create(th, "w1", st_th_entry, &a1, 0, 0,
                                    &id1).status == FINTE_OK);
        ST(id0 == 2 && id1 == 3 && tf->thread_count == 3);
        st_th_target = th;
        ST(finte_flow_start(th).status == FINTE_OK);
        ST(finte_flow_start(ctrl).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_th_done == 2);
        ST(st_th_runs == 6);
        ST(st_th_violations == 0);
        ST(st_th_max_running == 1);
        ST(st_th_join_status[0] == FINTE_OK && st_th_join_code[0] == 0);
        ST(st_th_join_status[1] == FINTE_OK && st_th_join_code[1] == 0);
        ST(st_th_join_status[2] == FINTE_OK && st_th_join_code[2] == 7);
        ST(st_th_join_status[3] == FINTE_OK && st_th_join_code[3] == 0);
        ST(st_th_self_join == FINTE_ERR_DEADLOCK);
        ST(st_th_bad_join == FINTE_ERR_NOENT);
        ST(tf->state == FINTE_FLOW_DEAD);
        ST(!finte_flow_alive(th));
    }

    finte_reset();
    st_th_running = 0;
    st_th_max_running = 0;
    st_th_violations = 0;
    st_th_done = 0;
    st_th_runs = 0;
    fhandle_t ph = finte_flow_create_mode("st-parallel", &st_p_th_primary,
                                          4096, FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_PARALLEL);
    fflow_t *pf = finte_flow_lookup(ph);
    ST(pf != NULL);
    if (pf) {
        static struct st_th_arg pa0 = { 0, 0 };
        static struct st_th_arg pa1 = { 0, 0 };
        ST(finte_flow_thread_create(ph, "pw0", st_th_entry, &pa0, 0, 0,
                                    NULL).status == FINTE_OK);
        ST(finte_flow_thread_create(ph, "pw1", st_th_entry, &pa1, 0, 0,
                                    NULL).status == FINTE_OK);
        ST(pf->mode == FINTE_FLOW_MODE_PARALLEL);
        ST(pf->thread_count == 3);
        ST(finte_flow_start(ph).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_th_done == 3);
        ST(st_th_runs == 9);
        ST(st_th_max_running >= 2);
        ST(st_th_violations == 0);
    }

    finte_reset();
    st_th_cap_ok = 0;
    fhandle_t file = finte_file_create("st-shared.txt", "SHARED", 6);
    fhandle_t caph = finte_flow_create_mode("st-cap", &st_p_th_cap, 4096,
                                            FINTE_PERSONA_NATIVE,
                                            FINTE_FLOW_MODE_PARALLEL);
    fflow_t *capf = finte_flow_lookup(caph);
    ST(file != FINTE_HANDLE_NONE && capf != NULL);
    if (capf) {
        ST(finte_cap_install(capf, file, FINTE_R_READ) == 0);
        ST(finte_cap_table_count(capf) == 1);
        ST(finte_flow_thread_create(caph, "cap-w", st_th_cap_entry, NULL,
                                    0, 0, NULL).status == FINTE_OK);
        ST(finte_cap_table_count(capf) == 1);
        ST(finte_flow_start(caph).status == FINTE_OK);
        finte_run();
        ST(st_th_cap_ok == 2);
    }

    finte_reset();
    st_fuel_done = 0;
    uint64_t burned0 = finte_get_stats().fuel_burned;
    fhandle_t fh = finte_flow_create_mode("st-fuel-flow", &st_p_fuel, 24,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_PARALLEL);
    fflow_t *ff = finte_flow_lookup(fh);
    ST(ff != NULL);
    if (ff) {
        ST(finte_flow_thread_create(fh, "fuel-w", st_fuel_entry, NULL,
                                    0, 0, NULL).status == FINTE_OK);
        ST(ff->thread_count == 2 && ff->fuel_max == 24 && ff->fuel == 24);
        ST(finte_flow_start(fh).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_fuel_done == 2);
        ST(ff->stats.slices == 10);
        ST(ff->stats.fuel_used == 240);
        ST(finte_get_stats().fuel_burned - burned0 == 240);
        ST(finte_get_stats().epochs >= 9);
        ST(ff->state == FINTE_FLOW_DEAD);
    }
}

static volatile int st_sp_counter;
static volatile int st_sp_finished;
static volatile int st_sp_stop;
static volatile int st_sp_advanced;
static fhandle_t st_sp_handle;
static int st_sp_suspend_status;
static int st_sp_suspend_state;
static int st_sp_suspend_flag;
static int st_sp_double;
static int st_sp_frozen;
static int st_sp_resume_status;
static int st_sp_join_status;
static int st_sp_join_code;
static int st_sp_final_state;

static void st_sp_target(fflow_t *f)
{
    while (!__atomic_load_n(&st_sp_stop, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&st_sp_counter, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
    __atomic_store_n(&st_sp_finished, 1, __ATOMIC_SEQ_CST);
}

static const fprogram_t st_p_sp_target = { "st-sp-target", st_sp_target,
                                           4096 };

static void st_sp_controller(fflow_t *f)
{
    for (int i = 0; i < 1000 &&
                    __atomic_load_n(&st_sp_counter, __ATOMIC_SEQ_CST) < 2;
         i++) {
        fx_yield(f);
    }
    st_sp_suspend_status = finte_flow_suspend(st_sp_handle).status;
    fflow_t *tf = finte_flow_lookup(st_sp_handle);
    st_sp_suspend_state = tf ? (int)tf->state : -1;
    st_sp_suspend_flag = tf ? (int)tf->suspended : -1;
    st_sp_double = finte_flow_suspend(st_sp_handle).status;
    int before = __atomic_load_n(&st_sp_counter, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 5; i++) {
        fx_yield(f);
    }
    st_sp_frozen =
        __atomic_load_n(&st_sp_counter, __ATOMIC_SEQ_CST) == before;
    st_sp_resume_status = finte_flow_resume(st_sp_handle).status;
    for (int i = 0; i < 10000 &&
                    __atomic_load_n(&st_sp_counter, __ATOMIC_SEQ_CST) <=
                        before;
         i++) {
        fx_yield(f);
    }
    st_sp_advanced =
        __atomic_load_n(&st_sp_counter, __ATOMIC_SEQ_CST) > before;
    __atomic_store_n(&st_sp_stop, 1, __ATOMIC_SEQ_CST);
    int code = -1;
    st_sp_join_status = finte_flow_thread_join(st_sp_handle, 1, &code).status;
    st_sp_join_code = code;
    fflow_t *tf2 = finte_flow_lookup(st_sp_handle);
    st_sp_final_state = tf2 ? (int)tf2->state : -1;
}

static const fprogram_t st_p_sp_ctrl = { "st-sp-ctrl", st_sp_controller, 8192 };

static volatile int st_bw_got;
static volatile uint64_t st_bw_val;
static volatile int st_bw_done;
static fhandle_t st_bw_handle;
static uint16_t st_bw_send_cap;
static int st_bw_pre_state;
static int st_bw_susp_status;
static int st_bw_susp_state;
static int st_bw_send_status;
static int st_bw_still_zero;
static int st_bw_resume_status;
static int st_bw_join_status;
static int st_bw_join_code;
static int st_bw_final_state;

static void st_bw_target(fflow_t *f)
{
    fmsg_t m;
    fret_t r = fx_recv(f, 0, &m);
    if (!finte_failed(r)) {
        uint64_t v = 0;
        finte_memcpy(&v, m.data, sizeof(v));
        __atomic_store_n(&st_bw_got, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&st_bw_val, v, __ATOMIC_SEQ_CST);
    }
    __atomic_store_n(&st_bw_done, 1, __ATOMIC_SEQ_CST);
}

static const fprogram_t st_p_bw_target = { "st-bw-target", st_bw_target,
                                           4096 };

static void st_bw_controller(fflow_t *f)
{
    for (int i = 0; i < 100; i++) {
        fflow_t *tf = finte_flow_lookup(st_bw_handle);
        if (tf && tf->state == FINTE_FLOW_BLOCKED) {
            break;
        }
        fx_yield(f);
    }
    fflow_t *tf = finte_flow_lookup(st_bw_handle);
    st_bw_pre_state = tf ? (int)tf->state : -1;
    st_bw_susp_status = finte_flow_suspend(st_bw_handle).status;
    fflow_t *tf2 = finte_flow_lookup(st_bw_handle);
    st_bw_susp_state = tf2 ? (int)tf2->state : -1;
    uint64_t val = 0xABCDEF1234567890ull;
    st_bw_send_status =
        fx_try_send(f, st_bw_send_cap, 7, &val, sizeof(val)).status;
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    st_bw_still_zero = __atomic_load_n(&st_bw_got, __ATOMIC_SEQ_CST) == 0;
    st_bw_resume_status = finte_flow_resume(st_bw_handle).status;
    int code = -1;
    st_bw_join_status = finte_flow_thread_join(st_bw_handle, 1, &code).status;
    st_bw_join_code = code;
    fflow_t *tf3 = finte_flow_lookup(st_bw_handle);
    st_bw_final_state = tf3 ? (int)tf3->state : -1;
}

static const fprogram_t st_p_bw_ctrl = { "st-bw-ctrl", st_bw_controller,
                                         8192 };

static volatile int st_tm_counter;
static volatile int st_tm_waiter_done;
static fhandle_t st_tm_handle;
static fhandle_t st_tm_waiter_handle;
static fflow_t *st_tm_target_flow;
static int st_tm_term_status;
static int st_tm_state;
static int st_tm_running;
static int st_tm_caps;
static int st_tm_frozen;
static int st_tm_join_status;
static int st_tm_join_code;
static int st_tm_waiter_ok;

static void st_tm_target(fflow_t *f)
{
    for (int i = 0; i < 150; i++) {
        __atomic_add_fetch(&st_tm_counter, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static const fprogram_t st_p_tm_target = { "st-tm-target", st_tm_target,
                                           8192 };

static void st_tm_waiter(fflow_t *f)
{
    finte_flow_wait_for(f, st_tm_target_flow);
    __atomic_store_n(&st_tm_waiter_done, 1, __ATOMIC_SEQ_CST);
}

static const fprogram_t st_p_tm_waiter = { "st-tm-waiter", st_tm_waiter,
                                           4096 };

static void st_tm_controller(fflow_t *f)
{
    for (int i = 0; i < 200 &&
                    __atomic_load_n(&st_tm_counter, __ATOMIC_SEQ_CST) < 2;
         i++) {
        fx_yield(f);
    }
    st_tm_term_status = finte_flow_terminate(st_tm_handle, 42).status;
    fflow_t *tf = finte_flow_lookup(st_tm_handle);
    st_tm_state = tf ? (int)tf->state : -1;
    st_tm_running = tf ? (int)tf->running_threads : -1;
    st_tm_caps = tf ? (int)finte_cap_table_count(tf) : -1;
    int before = __atomic_load_n(&st_tm_counter, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    st_tm_frozen =
        __atomic_load_n(&st_tm_counter, __ATOMIC_SEQ_CST) == before &&
        before < 150;
    int code = -1;
    st_tm_join_status = finte_flow_thread_join(st_tm_handle, 1, &code).status;
    st_tm_join_code = code;
    int wcode = -1;
    (void)finte_flow_thread_join(st_tm_waiter_handle, 1, &wcode);
    st_tm_waiter_ok = __atomic_load_n(&st_tm_waiter_done, __ATOMIC_SEQ_CST);
}

static const fprogram_t st_p_tm_ctrl = { "st-tm-ctrl", st_tm_controller,
                                         8192 };

static volatile int st_ft_iters;
static fhandle_t st_ft_handle;
static int st_ft_join1_status;
static int st_ft_join2_status;
static int st_ft_join1_code;
static int st_ft_join2_code;
static int st_ft_state;
static int st_ft_exit;
static int st_ft_ctrl_done;

static void st_ft_primary(fflow_t *f)
{
    for (int i = 0; i < 100; i++) {
        __atomic_add_fetch(&st_ft_iters, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static void st_ft_secondary(fflow_t *f, void *arg)
{
    (void)arg;
    fx_yield(f);
    finte_flow_terminate(finte_flow_handle(f), 77);
}

static const fprogram_t st_p_ft_primary = { "st-ft-primary", st_ft_primary,
                                            8192 };

static void st_ft_controller(fflow_t *f)
{
    for (int i = 0; i < 100 && st_ft_iters < 1; i++) {
        fx_yield(f);
    }
    int c1 = -1, c2 = -1;
    st_ft_join1_status = finte_flow_thread_join(st_ft_handle, 1, &c1).status;
    st_ft_join2_status = finte_flow_thread_join(st_ft_handle, 2, &c2).status;
    st_ft_join1_code = c1;
    st_ft_join2_code = c2;
    fflow_t *tf = finte_flow_lookup(st_ft_handle);
    st_ft_state = tf ? (int)tf->state : -1;
    st_ft_exit = tf ? (int)tf->exit_code : -1;
    st_ft_ctrl_done = 1;
}

static const fprogram_t st_p_ft_ctrl = { "st-ft-ctrl", st_ft_controller,
                                         8192 };

static volatile int st_grp_c1;
static volatile int st_grp_c2;
static volatile int st_grp_release;
static fhandle_t st_grp_handle;
static fhandle_t st_grp_h1;
static fhandle_t st_grp_h2;
static int st_grp_susp_status;
static int st_grp_susp_states;
static int st_grp_double;
static int st_grp_frozen;
static int st_grp_resume_status;
static int st_grp_join1;
static int st_grp_join2;
static int st_grp_final_states;
static int st_grp_term_status;
static int st_grp_term_status2;
static int st_grp_term_states;
static int st_grp_term_frozen;
static int st_grp_term_joins;

static void st_grp1(fflow_t *f)
{
    while (!__atomic_load_n(&st_grp_release, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&st_grp_c1, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static void st_grp2(fflow_t *f)
{
    while (!__atomic_load_n(&st_grp_release, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&st_grp_c2, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static const fprogram_t st_p_grp1 = { "st-grp1", st_grp1, 4096 };
static const fprogram_t st_p_grp2 = { "st-grp2", st_grp2, 4096 };

static void st_grp_scontroller(fflow_t *f)
{
    for (int i = 0; i < 2000 && (st_grp_c1 < 1 || st_grp_c2 < 1); i++) {
        fx_yield(f);
    }
    st_grp_susp_status = finte_flow_group_suspend(st_grp_handle).status;
    fflow_t *m1 = finte_flow_lookup(st_grp_h1);
    fflow_t *m2 = finte_flow_lookup(st_grp_h2);
    st_grp_susp_states =
        m1 && m2 && m1->state == FINTE_FLOW_SUSPENDED &&
        m2->state == FINTE_FLOW_SUSPENDED;
    int b1 = st_grp_c1;
    int b2 = st_grp_c2;
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    st_grp_frozen = st_grp_c1 == b1 && st_grp_c2 == b2;
    st_grp_double = finte_flow_group_suspend(st_grp_handle).status;
    st_grp_resume_status = finte_flow_group_resume(st_grp_handle).status;
    __atomic_store_n(&st_grp_release, 1, __ATOMIC_SEQ_CST);
    int c1 = -1, c2 = -1;
    st_grp_join1 = finte_flow_thread_join(st_grp_h1, 1, &c1).status;
    st_grp_join2 = finte_flow_thread_join(st_grp_h2, 1, &c2).status;
    fflow_t *m1b = finte_flow_lookup(st_grp_h1);
    fflow_t *m2b = finte_flow_lookup(st_grp_h2);
    st_grp_final_states =
        m1b && m2b && m1b->state == FINTE_FLOW_DEAD &&
        m2b->state == FINTE_FLOW_DEAD;
}

static const fprogram_t st_p_grp_sctrl = { "st-grp-sctrl", st_grp_scontroller,
                                           8192 };

static void st_grp_tcontroller(fflow_t *f)
{
    for (int i = 0; i < 2000 && (st_grp_c1 < 1 || st_grp_c2 < 1); i++) {
        fx_yield(f);
    }
    st_grp_term_status = finte_flow_group_terminate(st_grp_handle, 55).status;
    fflow_t *m1 = finte_flow_lookup(st_grp_h1);
    fflow_t *m2 = finte_flow_lookup(st_grp_h2);
    st_grp_term_states =
        m1 && m2 && m1->state == FINTE_FLOW_DEAD &&
        m2->state == FINTE_FLOW_DEAD && m1->exit_code == 55 &&
        m2->exit_code == 55;
    int b1 = st_grp_c1;
    int b2 = st_grp_c2;
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    st_grp_term_frozen =
        st_grp_c1 == b1 && st_grp_c2 == b2 && b1 > 0 && b2 > 0;
    st_grp_term_status2 = finte_flow_group_terminate(st_grp_handle, 55).status;
    int c1 = -1, c2 = -1;
    fret_t r1 = finte_flow_thread_join(st_grp_h1, 1, &c1);
    fret_t r2 = finte_flow_thread_join(st_grp_h2, 1, &c2);
    st_grp_term_joins =
        !finte_failed(r1) && !finte_failed(r2) && c1 == 55 && c2 == 55;
}

static const fprogram_t st_p_grp_tctrl = { "st-grp-tctrl", st_grp_tcontroller,
                                           8192 };

static void st_flow_suspend_groups(void)
{
    st_sp_counter = 0;
    st_sp_finished = 0;
    st_sp_stop = 0;
    st_sp_advanced = 0;
    st_sp_suspend_status = -1;
    st_sp_join_status = -1;
    st_sp_handle = finte_flow_create("st-sp-target", &st_p_sp_target, 64,
                                     FINTE_PERSONA_NATIVE);
    fhandle_t sc = finte_flow_create("st-sp-ctrl", &st_p_sp_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *sf = finte_flow_lookup(st_sp_handle);
    fflow_t *sctrl = finte_flow_lookup(sc);
    ST(st_sp_handle != FINTE_HANDLE_NONE && sc != FINTE_HANDLE_NONE &&
       sf && sctrl);
    if (sf && sctrl) {
        ST(finte_cap_install(sctrl, st_sp_handle, FINTE_R_CONTROL) == 0);
        ST(finte_flow_start(st_sp_handle).status == FINTE_OK);
        ST(finte_flow_start(sc).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_sp_suspend_status == FINTE_OK);
        ST(st_sp_suspend_state == FINTE_FLOW_SUSPENDED);
        ST(st_sp_suspend_flag == 1);
        ST(st_sp_double == FINTE_ERR_STATE);
        ST(st_sp_frozen);
        ST(st_sp_resume_status == FINTE_OK);
        ST(st_sp_advanced);
        ST(st_sp_join_status == FINTE_OK && st_sp_join_code == 0);
        ST(st_sp_final_state == FINTE_FLOW_DEAD);
        ST(st_sp_finished == 1 && st_sp_counter > 2);
    }

    finte_reset();
    st_bw_got = 0;
    st_bw_done = 0;
    st_bw_join_status = -1;
    fhandle_t ch = finte_channel_create("st-bw-chan", 2);
    st_bw_handle = finte_flow_create("st-bw-target", &st_p_bw_target, 64,
                                     FINTE_PERSONA_NATIVE);
    fhandle_t bc = finte_flow_create("st-bw-ctrl", &st_p_bw_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *bf = finte_flow_lookup(st_bw_handle);
    fflow_t *bctrl = finte_flow_lookup(bc);
    ST(ch != FINTE_HANDLE_NONE && st_bw_handle != FINTE_HANDLE_NONE &&
       bc != FINTE_HANDLE_NONE && bf && bctrl);
    if (bf && bctrl) {
        ST(finte_cap_install(bctrl, st_bw_handle, FINTE_R_CONTROL) == 0);
        st_bw_send_cap = (uint16_t)finte_cap_install(bctrl, ch, FINTE_R_SEND);
        ST(st_bw_send_cap == 1);
        ST(finte_cap_install(bf, ch, FINTE_R_RECV) == 0);
        ST(finte_flow_start(st_bw_handle).status == FINTE_OK);
        ST(finte_flow_start(bc).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_bw_pre_state == FINTE_FLOW_BLOCKED);
        ST(st_bw_susp_status == FINTE_OK);
        ST(st_bw_susp_state == FINTE_FLOW_SUSPENDED);
        ST(st_bw_send_status == FINTE_OK);
        ST(st_bw_still_zero);
        ST(st_bw_resume_status == FINTE_OK);
        ST(st_bw_join_status == FINTE_OK && st_bw_join_code == 0);
        ST(st_bw_final_state == FINTE_FLOW_DEAD);
        ST(st_bw_done == 1);
        ST(st_bw_val == 0xABCDEF1234567890ull);
    }

    finte_reset();
    st_tm_counter = 0;
    st_tm_waiter_done = 0;
    st_tm_term_status = -1;
    st_tm_join_status = -1;
    st_tm_handle = finte_flow_create("st-tm-target", &st_p_tm_target, 128,
                                     FINTE_PERSONA_NATIVE);
    fhandle_t w = finte_flow_create("st-tm-waiter", &st_p_tm_waiter, 4096,
                                    FINTE_PERSONA_NATIVE);
    fhandle_t tc = finte_flow_create("st-tm-ctrl", &st_p_tm_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    st_tm_waiter_handle = w;
    fflow_t *tf = finte_flow_lookup(st_tm_handle);
    fflow_t *wf = finte_flow_lookup(w);
    fflow_t *tctrl = finte_flow_lookup(tc);
    ST(st_tm_handle != FINTE_HANDLE_NONE && w != FINTE_HANDLE_NONE &&
       tc != FINTE_HANDLE_NONE && tf && wf && tctrl);
    if (tf && wf && tctrl) {
        st_tm_target_flow = tf;
        fhandle_t caph = finte_channel_create("st-tm-cap", 2);
        ST(caph != FINTE_HANDLE_NONE);
        ST(finte_cap_install(tf, caph, FINTE_R_SEND) == 0);
        ST(finte_cap_install(tctrl, st_tm_handle, FINTE_R_CONTROL) == 0);
        ST(finte_cap_install(tctrl, w, FINTE_R_CONTROL) == 1);
        ST(finte_flow_start(st_tm_handle).status == FINTE_OK);
        ST(finte_flow_start(w).status == FINTE_OK);
        ST(finte_flow_start(tc).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_tm_term_status == FINTE_OK);
        ST(st_tm_state == FINTE_FLOW_DEAD);
        ST(st_tm_running == 0);
        ST(st_tm_caps == 0);
        ST(st_tm_frozen);
        ST(st_tm_join_status == FINTE_OK && st_tm_join_code == 42);
        ST(st_tm_waiter_ok == 1);
        ST(tf->state == FINTE_FLOW_DEAD && tf->exit_code == 42);
    }

    finte_reset();
    st_ft_iters = 0;
    st_ft_ctrl_done = 0;
    st_ft_handle = finte_flow_create_mode("st-ft-flow", &st_p_ft_primary, 128,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_PARALLEL);
    fhandle_t fc = finte_flow_create("st-ft-ctrl", &st_p_ft_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *ftf = finte_flow_lookup(st_ft_handle);
    fflow_t *fctrl = finte_flow_lookup(fc);
    ST(st_ft_handle != FINTE_HANDLE_NONE && fc != FINTE_HANDLE_NONE &&
       ftf && fctrl);
    if (ftf && fctrl) {
        ST(finte_flow_thread_create(st_ft_handle, "ft-w", st_ft_secondary,
                                    NULL, 0, 0, NULL).status == FINTE_OK);
        ST(finte_cap_install(fctrl, st_ft_handle, FINTE_R_CONTROL) == 0);
        ST(finte_flow_start(st_ft_handle).status == FINTE_OK);
        ST(finte_flow_start(fc).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_ft_ctrl_done == 1);
        ST(st_ft_join1_status == FINTE_OK && st_ft_join1_code == 77);
        ST(st_ft_join2_status == FINTE_OK && st_ft_join2_code == 77);
        ST(st_ft_state == FINTE_FLOW_DEAD && st_ft_exit == 77);
        ST(st_ft_iters < 100);
    }

    finte_reset();
    st_grp_c1 = 0;
    st_grp_c2 = 0;
    st_grp_release = 0;
    st_grp_handle = finte_flow_group_create("st-grp-susp");
    st_grp_h1 = finte_flow_create("st-grp1", &st_p_grp1, 4096,
                                  FINTE_PERSONA_NATIVE);
    st_grp_h2 = finte_flow_create("st-grp2", &st_p_grp2, 4096,
                                  FINTE_PERSONA_NATIVE);
    fhandle_t gc = finte_flow_create("st-grp-sctrl", &st_p_grp_sctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *g1 = finte_flow_lookup(st_grp_h1);
    fflow_t *g2 = finte_flow_lookup(st_grp_h2);
    fflow_t *gcf = finte_flow_lookup(gc);
    ST(st_grp_handle != FINTE_HANDLE_NONE &&
       st_grp_h1 != FINTE_HANDLE_NONE && st_grp_h2 != FINTE_HANDLE_NONE &&
       gc != FINTE_HANDLE_NONE && g1 && g2 && gcf);
    if (g1 && g2 && gcf) {
        ST(finte_flow_group_count(st_grp_handle) == 0);
        ST(finte_flow_group_add(FINTE_HANDLE_NONE, st_grp_h1).status ==
           FINTE_ERR_NOENT);
        ST(finte_flow_group_suspend(FINTE_HANDLE_NONE).status ==
           FINTE_ERR_NOENT);
        ST(finte_flow_group_add(st_grp_handle, st_grp_h1).status == FINTE_OK);
        ST(finte_flow_group_add(st_grp_handle, st_grp_h2).status == FINTE_OK);
        ST(finte_flow_group_count(st_grp_handle) == 2);
        ST(finte_flow_group_add(st_grp_handle, st_grp_h1).status == FINTE_OK);
        ST(finte_flow_group_count(st_grp_handle) == 2);
        ST(finte_cap_table_count(g1) == 0 &&
           finte_cap_table_count(g2) == 0);
        ST(finte_flow_start(st_grp_h1).status == FINTE_OK);
        ST(finte_flow_start(st_grp_h2).status == FINTE_OK);
        ST(finte_flow_start(gc).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_grp_susp_status == FINTE_OK);
        ST(st_grp_susp_states == 1);
        ST(st_grp_frozen == 1);
        ST(st_grp_double == FINTE_OK);
        ST(st_grp_resume_status == FINTE_OK);
        ST(st_grp_join1 == FINTE_OK && st_grp_join2 == FINTE_OK);
        ST(st_grp_final_states == 1);
        ST(st_grp_c1 > 0 && st_grp_c2 > 0);
        ST(finte_flow_group_count(st_grp_handle) == 2);
        ST(finte_flow_group_terminate(st_grp_handle, 1).status == FINTE_OK);
        ST(finte_flow_group_remove(st_grp_handle, st_grp_h1).status ==
           FINTE_OK);
        ST(finte_flow_group_remove(st_grp_handle, st_grp_h2).status ==
           FINTE_OK);
        ST(finte_flow_group_count(st_grp_handle) == 0);
        finte_node_unref(st_grp_handle);
    }

    finte_reset();
    st_grp_c1 = 0;
    st_grp_c2 = 0;
    st_grp_release = 0;
    st_grp_handle = finte_flow_group_create("st-grp-term");
    st_grp_h1 = finte_flow_create("st-grp1", &st_p_grp1, 4096,
                                  FINTE_PERSONA_NATIVE);
    st_grp_h2 = finte_flow_create("st-grp2", &st_p_grp2, 4096,
                                  FINTE_PERSONA_NATIVE);
    gc = finte_flow_create("st-grp-tctrl", &st_p_grp_tctrl, 8192,
                           FINTE_PERSONA_NATIVE);
    g1 = finte_flow_lookup(st_grp_h1);
    g2 = finte_flow_lookup(st_grp_h2);
    gcf = finte_flow_lookup(gc);
    ST(g1 && g2 && gcf && st_grp_handle != FINTE_HANDLE_NONE);
    if (g1 && g2 && gcf) {
        ST(finte_flow_group_add(st_grp_handle, st_grp_h1).status == FINTE_OK);
        ST(finte_flow_group_add(st_grp_handle, st_grp_h2).status == FINTE_OK);
        ST(finte_flow_start(st_grp_h1).status == FINTE_OK);
        ST(finte_flow_start(st_grp_h2).status == FINTE_OK);
        ST(finte_flow_start(gc).status == FINTE_OK);
        finte_run();
        ST(finte_run_status() == FINTE_OK);
        ST(st_grp_term_status == FINTE_OK);
        ST(st_grp_term_states == 1);
        ST(st_grp_term_frozen == 1);
        ST(st_grp_term_status2 == FINTE_OK);
        ST(st_grp_term_joins == 1);
        finte_node_unref(st_grp_handle);
    }
}

int finte_selftest_run(int verbose, fselftest_report_t *out)
{
    fselftest_report_t local;
    if (!out) {
        out = &local;
    }
    finte_memset(out, 0, sizeof(*out));
    hal_watchdog_suspend();
    if (!finte_is_initialized()) {
        finte_init();
    }

    st_verbose = verbose;
    st_checks = 0;
    st_fails = 0;
    st_failed_section[0] = '\0';
    int ld_self = finte_lockdep_self_test();
    if (st_verbose >= 1) {
        st_print("[post] core self-check\n");
    }

    st_run("objects", st_objects);
    st_run("capabilities", st_caps);
    st_run("channels", st_channels);
    st_run("arenas", st_arena);
    st_run("scheduler", st_scheduler);
    st_run("flow lifecycle", st_flow_lifecycle);
    st_run("flow threads", st_flow_threads);
    st_run("flow suspend groups", st_flow_suspend_groups);
    st_run("linux persona", st_persona);

    uint32_t ld_violations = finte_lockdep_violations();
    if (!ld_self || ld_violations != 0) {
        st_fails++;
        if (st_failed_section[0] == '\0') {
            finte_strlcpy(st_failed_section, "lockdep",
                          sizeof(st_failed_section));
        }
    }
    out->sections = 9;
    out->checks = (uint32_t)st_checks;
    out->failures = (uint32_t)st_fails;
    finte_strlcpy(out->failed_section, st_failed_section,
                  sizeof(out->failed_section));

    if (st_verbose >= 1) {
        const volatile void *bf = NULL;
        const volatile void *bt = NULL;
        finte_lockdep_last_bad(&bf, &bt);
        st_print("[post] lockdep: locks=%u acquired=%llu violations=%u "
                 "self-test=%s depth=%u bad=%llx->%llx\n",
                 finte_lockdep_locks(),
                 (unsigned long long)finte_lockdep_acquisitions(),
                 (unsigned)ld_violations, ld_self ? "OK" : "FAIL",
                 (unsigned)finte_lockdep_depth(),
                 (unsigned long long)(uintptr_t)bf,
                 (unsigned long long)(uintptr_t)bt);
        if (st_fails == 0) {
            st_print("[post] self-check PASS: 9 sections, %d checks\n", st_checks);
        } else {
            st_print("[post] self-check FAIL: %d/%d checks, section=%s\n",
                     st_fails, st_checks,
                     st_failed_section[0] ? st_failed_section : "unknown");
        }
    }

    finte_reset();
    hal_watchdog_resume();
    return st_fails == 0 ? 0 : -1;
}
