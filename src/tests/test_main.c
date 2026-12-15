#include "finte/finte.h"
#include "finte/syscall_matrix.h"
#include "finte/abi.h"
#include "finte/compat_runtime.h"
#include "finte/platform.h"
#include "finte/ansi.h"
#include "finte/boot.h"
#include "finte/demo.h"
#include "finte/guest.h"
#include "finte/net.h"
#include "finte/lockdep.h"

#include <stdio.h>

static int g_pass;
static int g_fail;
static const char *g_test;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("    [fail] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

#define CHECK_OK(expr) CHECK((expr).status == FINTE_OK)
#define CHECK_ERR(expr, err) CHECK((expr).status == (err))

static fflow_t *make_flow(const char *name, const fprogram_t *prog,
                          uint32_t fuel, fhandle_t *out)
{
    fhandle_t h = finte_flow_create(name, prog, fuel, FINTE_PERSONA_NATIVE);
    if (out) {
        *out = h;
    }
    return finte_flow_lookup(h);
}

static fflow_t *flow_with_handle(const char *name, const fprogram_t *prog,
                                 uint32_t fuel)
{
    return make_flow(name, prog, fuel, NULL);
}

static void test_handles(void)
{
    fhandle_t ch = finte_channel_create("ch", 4);
    CHECK(ch != FINTE_HANDLE_NONE);
    CHECK(finte_node_type(ch) == FINTE_NODE_CHANNEL);

    fflow_t *holder = flow_with_handle("holder", NULL, 1024);
    CHECK(holder != NULL);
    int cap = finte_cap_install(holder, ch, FINTE_R_SEND | FINTE_R_RECV);
    CHECK(cap == 0);
    CHECK(finte_node_type(ch) == FINTE_NODE_CHANNEL);
    CHECK(finte_cap_drop_index(holder, (uint16_t)cap) == 0);
    CHECK(finte_node_type(ch) == FINTE_NODE_FREE);

    fhandle_t ch2 = finte_channel_create("ch2", 4);
    CHECK(ch2 != FINTE_HANDLE_NONE);
    CHECK(ch2 != ch);
    CHECK(finte_node_type(ch2) == FINTE_NODE_CHANNEL);
    CHECK(finte_node_type(ch) == FINTE_NODE_FREE);

    /* Resource-bound namespace views normalize paths and reject escapes. */
    fhandle_t ns = finte_namespace_create_at("view", "/mnt/data");
    CHECK(ns != FINTE_HANDLE_NONE);
    const char *root = NULL;
    char ns_name[FINTE_NAME_MAX];
    CHECK_OK(finte_namespace_lookup(ns, &root, ns_name, sizeof(ns_name)));
    CHECK(root && finte_strcmp(root, "/mnt/data") == 0);
    CHECK(finte_strcmp(ns_name, "view") == 0);
    char resolved[64];
    CHECK(finte_namespace_resolve_path(root, "/file.txt", resolved,
                                       sizeof(resolved)) == 0);
    CHECK(finte_strcmp(resolved, "/mnt/data/file.txt") == 0);
    CHECK(finte_namespace_resolve_path(root, "sub//file", resolved,
                                       sizeof(resolved)) == 0);
    CHECK(finte_strcmp(resolved, "/mnt/data/sub/file") == 0);
    CHECK(finte_namespace_resolve_path(root, "../escape", resolved,
                                       sizeof(resolved)) != 0);
    CHECK(finte_namespace_resolve_path("/", "/hello.txt", resolved,
                                       sizeof(resolved)) == 0);
    CHECK(finte_strcmp(resolved, "/hello.txt") == 0);
    fflow_t *ns_holder = flow_with_handle("ns-holder", NULL, 1024);
    CHECK(ns_holder != NULL);
    int ncap = finte_cap_install(ns_holder, ns, FINTE_R_READ | FINTE_R_WRITE);
    CHECK(ncap >= 0);
    CHECK(finte_cap_mask_type(ns_holder, FINTE_NODE_NAMESPACE,
                              FINTE_R_READ) == 1);
    fthread_t *ns_thread = finte_cap_target_thread(ns_holder);
    CHECK(ns_thread && ns_thread->caps[ncap].rights == FINTE_R_READ);
    CHECK(finte_cap_drop_index(ns_holder, (uint16_t)ncap) == 0);
    CHECK(finte_node_type(ns) == FINTE_NODE_FREE);

    /* Open file handles follow renames and are invalidated on unlink rather
     * than silently retargeting a newly created pathname. */
    ffile_t *ftmp = &finte_core.files[0];
    finte_memset(ftmp, 0, sizeof(*ftmp));
    ftmp->in_use = 1;
    ftmp->backend = 1;
    ftmp->rights = FINTE_R_READ;
    finte_strlcpy(ftmp->path, "/mnt/old", sizeof(ftmp->path));
    finte_file_notify_rename("/mnt/old", "/mnt/new");
    CHECK(finte_strcmp(ftmp->path, "/mnt/new") == 0);
    /* Creating a replacement at the old name must not retarget the open
     * object; unlinking the old name does not invalidate it. */
    finte_file_notify_unlink("/mnt/old");
    CHECK(ftmp->deleted == 0);
    finte_file_notify_rename("/mnt/new", "/mnt/final");
    CHECK(finte_strcmp(ftmp->path, "/mnt/final") == 0);
    finte_file_notify_unlink("/mnt/final");
    CHECK(ftmp->deleted == 1);
    finte_memset(ftmp, 0, sizeof(*ftmp));

    /* Isolated path policy adapter helpers and namespace view resolution. */
    char norm[64];
    CHECK(finte_path_normalize("/mnt/data", "file.txt", norm,
                               sizeof(norm)) == 0);
    CHECK(finte_strcmp(norm, "/mnt/data/file.txt") == 0);
    CHECK(finte_path_normalize("/mnt/data", "../escape", norm,
                               sizeof(norm)) != 0);
    CHECK(finte_path_normalize("/", "./a//b", norm, sizeof(norm)) == 0);
    CHECK(finte_strcmp(norm, "/a/b") == 0);
    CHECK(finte_path_is_canonical("/a/b") == 1);
    CHECK(finte_path_is_canonical("/a/../b") == 0);
    fflow_t *vf = flow_with_handle("path-ns", NULL, 1024);
    CHECK(vf != NULL);
    if (vf) {
        fhandle_t ns1 = finte_namespace_create_at("alias-a", "/alpha");
        int c1 = finte_cap_install(vf, ns1, FINTE_R_READ);
        CHECK(c1 == 0);
        CHECK(finte_path_resolve_cap(vf, (uint16_t)c1, FINTE_R_READ,
                                     "item", norm, sizeof(norm)) == 0);
        CHECK(finte_strcmp(norm, "/alpha/item") == 0);
        CHECK(finte_cap_drop_index(vf, (uint16_t)c1) == 0);
        CHECK(finte_path_resolve_cap(vf, (uint16_t)c1, FINTE_R_READ,
                                     "item", norm, sizeof(norm)) != 0);
    }

    /* Composite mount namespace views: longest virtual prefix wins, mount
     * rights are ceilings independent of the capability rights, and real
     * path containment/mount-root checks follow the composed table. */
    fnamespace_mount_t mounts[2];
    finte_memset(mounts, 0, sizeof(mounts));
    finte_strlcpy(mounts[0].vpath, "/", sizeof(mounts[0].vpath));
    finte_strlcpy(mounts[0].root, "/alpha", sizeof(mounts[0].root));
    mounts[0].rights = FINTE_R_READ;
    finte_strlcpy(mounts[1].vpath, "/data", sizeof(mounts[1].vpath));
    finte_strlcpy(mounts[1].root, "/beta", sizeof(mounts[1].root));
    mounts[1].rights = FINTE_R_READ | FINTE_R_WRITE;
    fhandle_t comp = finte_namespace_compose("composed", mounts, 2);
    CHECK(comp != FINTE_HANDLE_NONE);
    if (comp != FINTE_HANDLE_NONE) {
        char out[FDISK_PATH_MAX];
        CHECK(finte_namespace_resolve_cap(comp, "/item", FINTE_R_READ, out,
                                          sizeof(out)) == 0 &&
              finte_strcmp(out, "/alpha/item") == 0);
        CHECK(finte_namespace_resolve_cap(comp, "/data/x",
                                          FINTE_R_READ | FINTE_R_WRITE, out,
                                          sizeof(out)) == 0 &&
              finte_strcmp(out, "/beta/x") == 0);
        CHECK(finte_namespace_resolve_cap(comp, "/item", FINTE_R_WRITE, out,
                                          sizeof(out)) != 0);
        CHECK(finte_namespace_resolve_cap(comp, "/item",
                                          FINTE_R_READ | FINTE_R_WRITE, out,
                                          sizeof(out)) != 0);
        CHECK(finte_namespace_resolve_cap(comp, "/../escape", FINTE_R_READ,
                                          out, sizeof(out)) != 0);
        CHECK(finte_namespace_contains_real(
                  comp, "/beta/x", FINTE_R_READ | FINTE_R_WRITE));
        CHECK(finte_namespace_contains_real(comp, "/alpha/x", FINTE_R_READ));
        CHECK(!finte_namespace_contains_real(comp, "/alpha/x",
                                             FINTE_R_READ | FINTE_R_WRITE));
        CHECK(!finte_namespace_contains_real(comp, "/other", FINTE_R_READ));
        CHECK(finte_namespace_is_mount_root(comp, "/alpha"));
        CHECK(finte_namespace_is_mount_root(comp, "/beta"));
        if (vf) {
            int cc = finte_cap_install(vf, comp, FINTE_R_READ | FINTE_R_WRITE);
            CHECK(cc >= 0);
            CHECK(finte_path_resolve_cap(vf, (uint16_t)cc,
                                         FINTE_R_READ | FINTE_R_WRITE,
                                         "/data/x", out, sizeof(out)) == 0 &&
                  finte_strcmp(out, "/beta/x") == 0);
            CHECK(finte_path_resolve_cap(vf, (uint16_t)cc, FINTE_R_READ,
                                         "/item", out, sizeof(out)) == 0 &&
                  finte_strcmp(out, "/alpha/item") == 0);
            if (cc >= 0) {
                CHECK(finte_cap_drop_index(vf, (uint16_t)cc) == 0);
            }
        }
        fnamespace_mount_t duplicate[2];
        duplicate[0] = mounts[0];
        duplicate[1] = mounts[0];
        CHECK(finte_namespace_compose("dup-vpath", duplicate, 2) ==
              FINTE_HANDLE_NONE);
        finte_node_unref(comp);
    }

    /* Device registry/manager metadata and explicit resource-right masks. */
    fhandle_t dm = finte_device_manager_handle();
    CHECK(finte_handle_valid(dm));
    uint32_t dc0 = finte_device_count();
    int dreg = finte_device_register("testdev0", 0x1234, 0x5678, 0, 2, 0,
                                     0x10000000ull, 0x1000, 11, 4);
    CHECK(dreg >= 0);
    CHECK(finte_device_count() == dc0 + 1);
    int found_dev = 0;
    for (uint32_t i = 0; i < finte_device_count(); i++) {
        fdevice_info_t di;
        if (finte_device_info_get(i, &di) == 0 &&
            finte_strcmp(di.name, "testdev0") == 0 && di.vendor == 0x1234 &&
            di.device == 0x5678 && di.irq == 11 && di.dma_max_pages == 4) {
            found_dev = 1;
        }
    }
    CHECK(found_dev == 1);
    CHECK(finte_device_register("baddev", 1, 2, 0, 0, 0, 0x1000, 0,
                                0, 1) < 0);
}

static void test_fs_service_primitives(void)
{
    CHECK(finte_disk_mount("ramfs", "/fs-test", "ramfs") == 0);
    fflow_t *f = flow_with_handle("fs-primitives", NULL, 1024);
    CHECK(f != NULL);
    if (!f) {
        (void)finte_disk_umount("/fs-test");
        return;
    }
    fhandle_t ns_rw = finte_namespace_create_at("fs-rw", "/fs-test");
    fhandle_t ns_ro = finte_namespace_create_at("fs-ro", "/fs-test");
    CHECK(ns_rw != FINTE_HANDLE_NONE && ns_ro != FINTE_HANDLE_NONE);
    int rwcap = finte_cap_install(f, ns_rw,
                                  FINTE_R_READ | FINTE_R_WRITE);
    int rocap = finte_cap_install(f, ns_ro, FINTE_R_READ);
    CHECK(rwcap >= 0 && rocap >= 0);

    int slot = -1;
    CHECK(finte_path_service_open(f, (uint16_t)rocap, "/fs-test/deny",
                                  FINTE_OPEN_WRITE | FINTE_OPEN_CREATE |
                                      FINTE_OPEN_TRUNC,
                                  &slot) < 0);
    CHECK(slot < 0);
    CHECK(finte_path_service_open(f, (uint16_t)rwcap, "/fs-test/item",
                                  FINTE_OPEN_WRITE | FINTE_OPEN_CREATE |
                                      FINTE_OPEN_TRUNC,
                                  &slot) == 0);
    fcap_t wcap;
    CHECK(slot >= 0 && finte_cap_check(f, (uint16_t)slot, 0, &wcap) == 0);
    if (slot >= 0) {
        CHECK(finte_file_handle_write(wcap.handle, "hello", 5) == 5);
    }
    fdfs_stat_t st;
    CHECK(finte_path_service_stat(f, (uint16_t)rwcap, "/fs-test/item", &st) ==
              0 &&
          st.size == 5);
    int rslot = -1;
    CHECK(finte_path_service_open(f, (uint16_t)rwcap, "/fs-test/item",
                                  FINTE_OPEN_READ, &rslot) == 0);
    fcap_t rcap;
    char buf[8];
    finte_memset(buf, 0, sizeof(buf));
    CHECK(rslot >= 0 && finte_cap_check(f, (uint16_t)rslot, 0, &rcap) == 0);
    if (rslot >= 0) {
        CHECK(finte_file_handle_read_at(rcap.handle, 0, buf, 5) == 5 &&
              finte_memcmp(buf, "hello", 5) == 0);
    }
    CHECK(finte_path_service_rename(f, (uint16_t)rwcap, "/fs-test/item",
                                    "/fs-test/renamed") == 0);
    CHECK(finte_path_service_stat(f, (uint16_t)rwcap, "/fs-test/item", &st) !=
          0);
    CHECK(finte_path_service_stat(f, (uint16_t)rwcap, "/fs-test/renamed",
                                  &st) == 0);
    if (rslot >= 0) {
        CHECK(finte_file_handle_read_at(rcap.handle, 0, buf, 5) == 5 &&
              finte_memcmp(buf, "hello", 5) == 0);
    }
    CHECK(finte_path_service_rename(f, (uint16_t)rwcap, "/fs-test/renamed",
                                    "/outside") != 0);
    CHECK(finte_path_service_unlink(f, (uint16_t)rwcap, "/fs-test/renamed") ==
          0);
    if (rslot >= 0) {
        CHECK(finte_file_handle_read_at(rcap.handle, 0, buf, 5) ==
              FINTE_ERR_NOENT);
    }
    CHECK(finte_path_service_stat(f, (uint16_t)rwcap, "/fs-test/renamed",
                                  &st) != 0);
    if (rslot >= 0) {
        (void)finte_cap_drop_index(f, (uint16_t)rslot);
    }
    if (slot >= 0) {
        (void)finte_cap_drop_index(f, (uint16_t)slot);
    }
    (void)finte_cap_drop_index(f, (uint16_t)rwcap);
    (void)finte_cap_drop_index(f, (uint16_t)rocap);
    CHECK(finte_disk_umount("/fs-test") == 0);
}

static void test_cap_rights(void)
{
    fhandle_t console = finte_console_create("console");
    CHECK(console != FINTE_HANDLE_NONE);
    fflow_t *f = flow_with_handle("reader", NULL, 1024);
    CHECK(f != NULL);

    CHECK(finte_cap_install(f, console, FINTE_R_SEND) == FINTE_ERR_PERM);
    int rd = finte_cap_install(f, console, FINTE_R_READ);
    int wr = finte_cap_install(f, console, FINTE_R_WRITE);
    CHECK(rd == 0);
    CHECK(wr == 1);
    CHECK_ERR(fx_console_write(f, (uint16_t)rd, "", 0), FINTE_ERR_PERM);
    CHECK_OK(fx_console_write(f, (uint16_t)wr, "", 0));

    fcap_info_t info;
    CHECK_OK(fx_cap_info(f, (uint16_t)wr, &info));
    CHECK(info.type == FINTE_NODE_CONSOLE);
    CHECK(info.rights == FINTE_R_WRITE);
    CHECK(info.handle == console);

    CHECK_OK(fx_cap_drop(f, (uint16_t)rd));
    CHECK_ERR(fx_cap_drop(f, (uint16_t)rd), FINTE_ERR_NOENT);
    CHECK_OK(fx_cap_dup(f, (uint16_t)wr, FINTE_R_WRITE));

    /* Revocation advances the object epoch; other copies become stale while
     * the caller's control capability stays usable. */
    fhandle_t rch = finte_channel_create("revoke", 1);
    fflow_t *rv = flow_with_handle("revoker", NULL, 1024);
    CHECK(rch != FINTE_HANDLE_NONE && rv != NULL);
    if (rch && rv) {
        int a = finte_cap_install(rv, rch,
                                  FINTE_R_SEND | FINTE_R_CONTROL);
        int b = finte_cap_install(rv, rch,
                                  FINTE_R_SEND | FINTE_R_CONTROL);
        CHECK(a == 0 && b == 1);
        CHECK_OK(fx_cap_revoke(rv, (uint16_t)a));
        fcap_info_t ri;
        CHECK_OK(fx_cap_info(rv, (uint16_t)a, &ri));
        CHECK_ERR(fx_cap_info(rv, (uint16_t)b, &ri), FINTE_ERR_NOENT);
    }
}

static void test_cap_grant(void)
{
    fhandle_t console = finte_console_create("console");
    fflow_t *sender = flow_with_handle("sender", NULL, 1024);
    fflow_t *receiver = flow_with_handle("receiver", NULL, 1024);
    CHECK(sender && receiver);

    int console_cap = finte_cap_install(sender, console, FINTE_R_READ | FINTE_R_WRITE);
    int target_cap = finte_cap_install(sender, receiver->self,
                                       FINTE_R_GRANT | FINTE_R_CONTROL);
    CHECK(console_cap == 0);
    CHECK(target_cap == 1);

    fret_t r = fx_cap_grant(sender, (uint16_t)target_cap, (uint16_t)console_cap,
                            FINTE_R_READ);
    CHECK_OK(r);
    CHECK(r.value == 0);
    fthread_t *rx_thread = finte_cap_target_thread(receiver);
    CHECK(rx_thread && rx_thread->caps[0].handle == console);
    CHECK(rx_thread && rx_thread->caps[0].rights == FINTE_R_READ);
    CHECK_ERR(fx_console_write(receiver, 0, "", 0), FINTE_ERR_PERM);

    r = fx_cap_grant(sender, (uint16_t)target_cap, (uint16_t)console_cap,
                     FINTE_R_WRITE | FINTE_R_READ | FINTE_R_GRANT);
    CHECK_ERR(r, FINTE_ERR_PERM);

    fcap_info_t info;
    CHECK_OK(fx_cap_info(receiver, 0, &info));
    CHECK(info.rights == FINTE_R_READ);

    /* Service discovery is scoped by the caller's namespace capability. */
    fhandle_t nsa = finte_namespace_create_at("svc-a", "/");
    fhandle_t nsb = finte_namespace_create_at("svc-b", "/other");
    fhandle_t svc_ch = finte_channel_create("svc-scope", 1);
    fflow_t *pa = flow_with_handle("svc-pa", NULL, 1024);
    fflow_t *pb = flow_with_handle("svc-pb", NULL, 1024);
    fflow_t *pc = flow_with_handle("svc-pc", NULL, 1024);
    CHECK(nsa && nsb && svc_ch && pa && pb && pc);
    if (nsa && nsb && svc_ch && pa && pb && pc) {
        CHECK(finte_cap_install(pa, nsa, FINTE_R_READ) == 0);
        CHECK(finte_cap_install(pb, nsa, FINTE_R_READ) == 0);
        CHECK(finte_cap_install(pc, nsb, FINTE_R_READ) == 0);
        CHECK(finte_cap_install(pa, svc_ch,
                                FINTE_R_SEND | FINTE_R_RECV |
                                    FINTE_R_GRANT) == 1);
        fproc_t proc_a = {0};
        fproc_t proc_b = {0};
        fproc_t proc_c = {0};
        proc_a.pid = 901;
        proc_a.flow = pa;
        proc_b.pid = 902;
        proc_b.flow = pb;
        proc_c.pid = 903;
        proc_c.flow = pc;
        CHECK(finte_service_register(&proc_a, "scoped", 1) == 0);
        int scoped_lk = finte_service_lookup(&proc_b, "scoped");
        CHECK(scoped_lk >= 0);
        if (scoped_lk >= 0) {
            CHECK_OK(fx_cap_drop(pb, (uint16_t)scoped_lk));
        }
        CHECK(finte_service_lookup(&proc_c, "scoped") < 0);
        CHECK(finte_cap_install(pb, svc_ch,
                                FINTE_R_SEND | FINTE_R_GRANT) == 1);
        CHECK(finte_service_register(&proc_b, "scoped", 1) ==
              FINTE_ERR_STATE);
        CHECK(finte_service_unregister(&proc_b, "scoped") ==
              FINTE_ERR_NOENT);
        fservice_audit_t au;
        finte_service_audit_get(&au);
        CHECK(au.registers >= 1 && au.lookups >= 1 &&
              au.lookup_denied >= 1);
        finte_service_owner_exit(proc_a.pid);
        CHECK(finte_service_count() == 0);

        /* Endpoint-backed service fails closed once the peer endpoint dies. */
        fhandle_t ea = FINTE_HANDLE_NONE;
        fhandle_t eb = FINTE_HANDLE_NONE;
        CHECK(finte_endpoint_create_pair("svc-ep", 1, &ea, &eb) == 0);
        fflow_t *pe = flow_with_handle("svc-ep-a", NULL, 1024);
        fflow_t *ce = flow_with_handle("svc-ep-b", NULL, 1024);
        fflow_t *peer = flow_with_handle("svc-ep-peer", NULL, 1024);
        CHECK(ea && eb && pe && ce && peer);
        if (ea && eb && pe && ce && peer) {
            CHECK(finte_cap_install(pe, nsa, FINTE_R_READ) == 0);
            CHECK(finte_cap_install(pe, ea,
                                    FINTE_R_SEND | FINTE_R_GRANT) == 1);
            CHECK(finte_cap_install(ce, nsa, FINTE_R_READ) == 0);
            CHECK(finte_cap_install(peer, eb, FINTE_R_RECV) == 0);
            fproc_t proc_e = {0};
            proc_e.pid = 904;
            proc_e.flow = pe;
            CHECK(finte_service_register_rights(&proc_e, "ep", 1,
                                                FINTE_R_SEND) == 0);
            int lk = finte_service_lookup(&proc_b, "ep");
            CHECK(lk >= 0);
            if (lk >= 0) {
                CHECK_OK(fx_cap_drop(pb, (uint16_t)lk));
            }
            CHECK_OK(fx_cap_drop(peer, 0));
            CHECK(finte_endpoint_is_live(ea) == 0);
            CHECK(finte_service_lookup(&proc_b, "ep") < 0);
            finte_service_owner_exit(proc_e.pid);
            CHECK(finte_service_count() == 0);
            CHECK_OK(fx_cap_drop(pe, 1));
            CHECK_OK(fx_cap_drop(pe, 0));
        }
    }
}

static void test_channel_fifo(void)
{
    fhandle_t ch = finte_channel_create("fifo", 4);
    fflow_t *tx = flow_with_handle("tx", NULL, 1024);
    fflow_t *rx = flow_with_handle("rx", NULL, 1024);
    CHECK(ch && tx && rx);
    CHECK(finte_cap_install(tx, ch, FINTE_R_SEND) == 0);
    CHECK(finte_cap_install(rx, ch, FINTE_R_RECV) == 0);

    for (uint32_t i = 0; i < 3; i++) {
        CHECK_OK(fx_try_send(tx, 0, i, &i, sizeof(i)));
    }
    fchan_info_t ci;
    CHECK_OK(fx_chan_info(tx, 0, &ci));
    CHECK(ci.count == 3);
    CHECK(ci.capacity == 4);

    for (uint32_t i = 0; i < 3; i++) {
        fmsg_t m;
        CHECK_OK(fx_try_recv(rx, 0, &m));
        CHECK(m.tag == i);
        CHECK(m.len == sizeof(uint32_t));
        uint32_t v = 0;
        finte_memcpy(&v, m.data, sizeof(v));
        CHECK(v == i);
    }
    fmsg_t empty;
    CHECK_ERR(fx_try_recv(rx, 0, &empty), FINTE_ERR_AGAIN);

    for (uint32_t i = 0; i < 4; i++) {
        CHECK_OK(fx_try_send(tx, 0, 100 + i, &i, sizeof(i)));
    }
    CHECK_ERR(fx_try_send(tx, 0, 999, &ch, sizeof(ch)), FINTE_ERR_AGAIN);
}

static volatile int g_ep_blocked_ready;
static volatile int g_ep_blocked_status;

static void ep_blocked_prog(fflow_t *f)
{
    g_ep_blocked_ready = 1;
    fmsg_t m;
    fret_t r = fx_recv(f, 0, &m);
    g_ep_blocked_status = r.status;
}

static const fprogram_t p_ep_blocked = { "ep-blocked", ep_blocked_prog, 1024 };

static void ep_closer_prog(fflow_t *f)
{
    for (int i = 0; i < 100 && !g_ep_blocked_ready; i++) {
        fx_yield(f);
    }
    (void)fx_chan_close(f, 0);
}

static const fprogram_t p_ep_closer = { "ep-closer", ep_closer_prog, 4096 };

static void test_channel_close(void)
{
    fhandle_t ch = finte_channel_create("close", 4);
    fflow_t *owner = flow_with_handle("owner", NULL, 1024);
    fflow_t *writer = flow_with_handle("writer", NULL, 1024);
    CHECK(ch && owner && writer);
    CHECK(finte_cap_install(owner, ch, FINTE_R_SEND | FINTE_R_RECV |
                                          FINTE_R_CONTROL) == 0);
    CHECK(finte_cap_install(writer, ch, FINTE_R_SEND) == 0);

    uint32_t v = 1;
    CHECK_OK(fx_try_send(owner, 0, 1, &v, sizeof(v)));
    CHECK_OK(fx_try_send(owner, 0, 2, &v, sizeof(v)));
    fchan_info_t ci;
    CHECK_OK(fx_chan_info(owner, 0, &ci));
    CHECK(ci.closed == 0);
    CHECK_ERR(fx_chan_close(writer, 0), FINTE_ERR_PERM);
    CHECK_OK(fx_chan_close(owner, 0));
    CHECK_OK(fx_chan_info(owner, 0, &ci));
    CHECK(ci.closed == 1);

    fmsg_t m;
    CHECK_OK(fx_try_recv(owner, 0, &m));
    CHECK_OK(fx_try_recv(owner, 0, &m));
    CHECK_ERR(fx_try_recv(owner, 0, &m), FINTE_ERR_EOF);
    CHECK_ERR(fx_try_send(owner, 0, 3, &v, sizeof(v)), FINTE_ERR_STATE);
    CHECK_OK(fx_chan_close(owner, 0));

    /* Paired endpoints: independent authority, drain on close, peer-death
     * notification, and queued capability release on channel destruction. */
    fhandle_t ea = FINTE_HANDLE_NONE;
    fhandle_t eb = FINTE_HANDLE_NONE;
    CHECK(finte_endpoint_create_pair("endpoints", 4, &ea, &eb) == 0);
    fflow_t *fa = flow_with_handle("ep-a", NULL, 1024);
    fflow_t *fb = flow_with_handle("ep-b", NULL, 1024);
    CHECK(ea && eb && fa && fb);
    if (ea && eb && fa && fb) {
        CHECK(finte_cap_install(fa, ea, FINTE_R_SEND | FINTE_R_RECV |
                                          FINTE_R_CONTROL) == 0);
        CHECK(finte_cap_install(fb, eb, FINTE_R_SEND | FINTE_R_RECV |
                                          FINTE_R_CONTROL) == 0);
        CHECK_OK(fx_send(fa, 0, 11, "ep", 2));
        fmsg_t em;
        CHECK_OK(fx_try_recv(fb, 0, &em));
        CHECK(em.tag == 11 && em.len == 2);
        CHECK_OK(fx_send(fa, 0, 12, "q", 1));
        CHECK_OK(fx_chan_close(fa, 0));
        fchan_info_t ei;
        CHECK_OK(fx_chan_info(fb, 0, &ei));
        CHECK((ei.flags & FCHAN_INFO_ENDPOINT) != 0);
        CHECK((ei.flags & FCHAN_INFO_PEER_CLOSED) != 0);
        CHECK_ERR(fx_send(fb, 0, 13, "x", 1), FINTE_ERR_STATE);
        CHECK_OK(fx_try_recv(fb, 0, &em));
        CHECK(em.tag == 12);
        CHECK_ERR(fx_try_recv(fb, 0, &em), FINTE_ERR_EOF);
        CHECK_OK(fx_cap_drop(fa, 0));
        CHECK_OK(fx_cap_drop(fb, 0));
    }

    fhandle_t qa = FINTE_HANDLE_NONE;
    fhandle_t qb = FINTE_HANDLE_NONE;
    CHECK(finte_endpoint_create_pair("ep-death", 2, &qa, &qb) == 0);
    fflow_t *qa_flow = flow_with_handle("ep-qa", NULL, 1024);
    fflow_t *qb_flow = flow_with_handle("ep-qb", NULL, 1024);
    fhandle_t qfile = finte_file_create("queued-cap", "cap", 3);
    CHECK(qa && qb && qa_flow && qb_flow && qfile);
    if (qa && qb && qa_flow && qb_flow && qfile) {
        CHECK(finte_cap_install(qa_flow, qa,
                                FINTE_R_SEND | FINTE_R_RECV |
                                    FINTE_R_CONTROL) == 0);
        CHECK(finte_cap_install(qb_flow, qb,
                                FINTE_R_SEND | FINTE_R_RECV |
                                    FINTE_R_CONTROL) == 0);
        int fcap = finte_cap_install(qa_flow, qfile,
                                     FINTE_R_READ | FINTE_R_GRANT);
        CHECK(fcap == 1);
        fmsg_t qm;
        finte_memset(&qm, 0, sizeof(qm));
        qm.cap_count = 1;
        qm.caps[0] = (uint16_t)fcap;
        CHECK_OK(fx_send_msg(qa_flow, 0, &qm, 0));
        CHECK(finte_node_refs(qfile) == 2);
        CHECK_OK(fx_cap_drop(qa_flow, (uint16_t)fcap));
        CHECK(finte_node_refs(qfile) == 1);
        CHECK_OK(fx_cap_drop(qb_flow, 0)); /* peer owner death */
        fchan_info_t qi;
        CHECK_OK(fx_chan_info(qa_flow, 0, &qi));
        CHECK((qi.flags & FCHAN_INFO_PEER_DEAD) != 0);
        CHECK_ERR(fx_send(qa_flow, 0, 14, "x", 1), FINTE_ERR_STATE);
        CHECK_OK(fx_cap_drop(qa_flow, 0));
        CHECK(finte_node_refs(qfile) == 0);
        CHECK(finte_node_type(qfile) == FINTE_NODE_FREE);
    }

    /* Closing the peer endpoint wakes a blocked receiver with EOF. */
    g_ep_blocked_ready = 0;
    g_ep_blocked_status = 1;
    fhandle_t ca = FINTE_HANDLE_NONE;
    fhandle_t cb = FINTE_HANDLE_NONE;
    CHECK(finte_endpoint_create_pair("ep-wake", 1, &ca, &cb) == 0);
    fflow_t *rf = flow_with_handle("ep-recv", &p_ep_blocked, 1024);
    fflow_t *cf = flow_with_handle("ep-close", &p_ep_closer, 4096);
    CHECK(ca && cb && rf && cf);
    if (ca && cb && rf && cf) {
        CHECK(finte_cap_install(rf, ca, FINTE_R_RECV) == 0);
        CHECK(finte_cap_install(cf, cb,
                                FINTE_R_SEND | FINTE_R_CONTROL) == 0);
        CHECK_OK(finte_flow_start(finte_flow_handle(rf)));
        CHECK_OK(finte_flow_start(finte_flow_handle(cf)));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_ep_blocked_status == FINTE_ERR_EOF);
    }
}

static void test_channel_caps(void)
{
    static const char payload[] = "CAPDATA";
    fhandle_t ch = finte_channel_create("caps", 4);
    fhandle_t file = finte_file_create("cap.txt", payload, sizeof(payload) - 1);
    fflow_t *tx = flow_with_handle("tx", NULL, 1024);
    fflow_t *rx = flow_with_handle("rx", NULL, 1024);
    CHECK(ch && file && tx && rx);
    CHECK(finte_cap_install(tx, ch, FINTE_R_SEND) == 0);
    CHECK(finte_cap_install(rx, ch, FINTE_R_RECV) == 0);
    int file_cap = finte_cap_install(tx, file,
                                     FINTE_R_READ | FINTE_R_GRANT);
    CHECK(file_cap == 1);

    fmsg_t msg;
    finte_memset(&msg, 0, sizeof(msg));
    msg.tag = 0xCAFE;
    msg.cap_count = 1;
    msg.caps[0] = (uint16_t)file_cap;
    msg.len = 2;
    msg.data[0] = 'h';
    msg.data[1] = 'i';
    CHECK_OK(fx_send_msg(tx, 0, &msg, 0));

    fmsg_t out;
    CHECK_OK(fx_recv_msg(rx, 0, &out, 0));
    CHECK(out.cap_count == 1);
    CHECK(out.tag == 0xCAFE);
    char buf[8];
    finte_memset(buf, 0, sizeof(buf));
    CHECK_OK(fx_file_read(rx, out.caps[0], 0, buf, sizeof(payload) - 1));
    CHECK(finte_memcmp(buf, payload, sizeof(payload) - 1) == 0);

    /* The sender keeps its cap: sending duplicates the reference. */
    finte_memset(buf, 0, sizeof(buf));
    CHECK_OK(fx_file_read(tx, (uint16_t)file_cap, 0, buf, sizeof(payload) - 1));
    CHECK(finte_memcmp(buf, payload, sizeof(payload) - 1) == 0);

    /* Attaching a capability without FINTE_R_GRANT is denied. */
    int no_grant = finte_cap_install(tx, file, FINTE_R_READ);
    CHECK(no_grant == 2);
    fmsg_t deny;
    finte_memset(&deny, 0, sizeof(deny));
    deny.cap_count = 1;
    deny.caps[0] = (uint16_t)no_grant;
    CHECK_ERR(fx_send_msg(tx, 0, &deny, 0), FINTE_ERR_PERM);
}

static void test_arena(void)
{
    fhandle_t ar = finte_arena_create("arena", 4096);
    fflow_t *f = flow_with_handle("user", NULL, 1024);
    CHECK(ar && f);
    int cap = finte_cap_install(f, ar, FINTE_R_WRITE);
    CHECK(cap == 0);

    uint64_t o1 = 0;
    uint64_t o2 = 0;
    uint64_t o3 = 0;
    CHECK_OK(fx_arena_alloc(f, 0, 100, 16, &o1));
    CHECK_OK(fx_arena_alloc(f, 0, 200, 16, &o2));
    CHECK(o1 != 0 && o2 != 0 && o2 > o1);

    fnode_t *n = finte_node_get(ar);
    CHECK(n != NULL);
    farena_t *a = &finte_core.arenas[n->index];
    CHECK(a->live_bytes >= 300);
    *(uint64_t *)(a->base + o1) = 0x12345678u;
    CHECK(*(uint64_t *)(a->base + o1) == 0x12345678u);

    CHECK_OK(fx_arena_free(f, 0, o1));
    CHECK_OK(fx_arena_free(f, 0, o2));
    CHECK(a->live_bytes == 0);
    CHECK_ERR(fx_arena_free(f, 0, o1), FINTE_ERR_INVAL);

    CHECK_OK(fx_arena_alloc(f, 0, 4000, 16, &o3));
    CHECK_OK(fx_arena_free(f, 0, o3));
    CHECK_ERR(fx_arena_alloc(f, 0, 5000, 16, &o3), FINTE_ERR_NOMEM);
    CHECK_ERR(fx_arena_alloc(f, 0, 64, 32, &o3), FINTE_ERR_INVAL);

    fhandle_t slice = finte_arena_create("slice", 3 * 4096);
    CHECK(slice != FINTE_HANDLE_NONE);
    int scap = finte_cap_install_arena_pages(f, slice, 1, 1,
                                             FINTE_R_WRITE);
    CHECK(scap >= 0);
    uint64_t so1 = 0;
    CHECK_OK(fx_arena_alloc(f, (uint16_t)scap, 64, 16, &so1));
    CHECK(so1 >= 4096 && so1 < 8192);
    CHECK_ERR(fx_arena_alloc(f, (uint16_t)scap, 5000, 16, &o3),
              FINTE_ERR_NOMEM);
    CHECK_ERR(fx_arena_free(f, (uint16_t)scap, 0), FINTE_ERR_PERM);
    fcap_info_t info;
    CHECK_OK(fx_cap_info(f, (uint16_t)scap, &info));
    CHECK(info.flags & FINTE_CAP_SCOPED);
    CHECK(info.offset == 4096 && info.length == 4096);
    CHECK_OK(fx_arena_free(f, (uint16_t)scap, so1));
}

static uint64_t g_counter;

static void count_program(fflow_t *f)
{
    (void)f;
    g_counter++;
}

static const fprogram_t p_count = { "count", count_program, 4096 };

static void test_spawn(void)
{
    g_counter = 0;
    for (uint32_t i = 0; i < 8; i++) {
        fhandle_t h = finte_flow_create("count", &p_count, 4096,
                                        FINTE_PERSONA_NATIVE);
        CHECK(h != FINTE_HANDLE_NONE);
        CHECK_OK(finte_flow_start(h));
    }
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_counter == 8);
    fstats_t s = finte_get_stats();
    CHECK(s.flows_started == 8);
    CHECK(s.flows_finished == 8);
    CHECK(s.flows_live == 0);
}

static int g_thread_ok;

static void thread_probe(fflow_t *f)
{
    fthread_t *t = finte_thread_current();
    g_thread_ok = t && t->flow == f && f->thread == t &&
                  t->state == FINTE_THREAD_RUNNING &&
                  f->state == FINTE_FLOW_RUNNING;
}

static const fprogram_t p_thread_probe = { "thread-probe", thread_probe, 1024 };

static void test_thread_model(void)
{
    g_thread_ok = 0;
    fhandle_t h = finte_flow_create("thread-test", &p_thread_probe, 1024,
                                    FINTE_PERSONA_NATIVE);
    fflow_t *f = finte_flow_lookup(h);
    CHECK(f != NULL);
    CHECK(f && f->thread != NULL);
    if (!f || !f->thread) {
        return;
    }
    CHECK(f->thread->flow == f);
    CHECK(f->thread->state == FINTE_THREAD_CREATED);
    CHECK(f->state == FINTE_FLOW_CREATED);
    CHECK_OK(finte_flow_start(h));
    CHECK(f->thread != NULL);
    CHECK(f->thread->state == FINTE_THREAD_READY);
    finte_run();
    CHECK(g_thread_ok == 1);
    CHECK(finte_get_stats().flows_finished >= 1);
}

static uint64_t g_sum;

static void producer10(fflow_t *f)
{
    for (uint64_t i = 0; i < 10; i++) {
        CHECK_OK(fx_send(f, 0, 1, &i, sizeof(i)));
    }
}

static void consumer10(fflow_t *f)
{
    for (int i = 0; i < 10; i++) {
        fmsg_t m;
        CHECK_OK(fx_recv(f, 0, &m));
        uint64_t v = 0;
        finte_memcpy(&v, m.data, sizeof(v));
        g_sum += v;
    }
}

static const fprogram_t p_prod = { "producer10", producer10, 8192 };
static const fprogram_t p_cons = { "consumer10", consumer10, 8192 };

static void test_blocking(void)
{
    g_sum = 0;
    fhandle_t ch = finte_channel_create("pipe", 2);
    fhandle_t ph = finte_flow_create("prod", &p_prod, 8192, FINTE_PERSONA_NATIVE);
    fhandle_t ch2 = finte_flow_create("cons", &p_cons, 8192, FINTE_PERSONA_NATIVE);
    fflow_t *p = finte_flow_lookup(ph);
    fflow_t *c = finte_flow_lookup(ch2);
    CHECK(ch && p && c);
    CHECK(finte_cap_install(p, ch, FINTE_R_SEND) == 0);
    CHECK(finte_cap_install(c, ch, FINTE_R_RECV) == 0);
    CHECK_OK(finte_flow_start(ph));
    CHECK_OK(finte_flow_start(ch2));
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_sum == 45);
    fstats_t s = finte_get_stats();
    CHECK(s.messages_sent == 10);
    CHECK(s.messages_received == 10);
}

static void blocked_forever(fflow_t *f)
{
    fmsg_t m;
    fx_recv(f, 0, &m);
}

static const fprogram_t p_blocked = { "blocked", blocked_forever, 1024 };

static void test_deadlock(void)
{
    fhandle_t ch = finte_channel_create("empty", 2);
    fhandle_t h = finte_flow_create("blocked", &p_blocked, 1024,
                                    FINTE_PERSONA_NATIVE);
    fflow_t *f = finte_flow_lookup(h);
    CHECK(ch && f);
    CHECK(finte_cap_install(f, ch, FINTE_R_RECV) == 0);
    CHECK_OK(finte_flow_start(h));
    finte_run();
    CHECK(finte_run_status() == FINTE_ERR_DEADLOCK);
    CHECK(finte_get_stats().deadlocks == 1);
    CHECK(f->state == FINTE_FLOW_BLOCKED);
    CHECK(finte_lockdep_self_test());
    CHECK(finte_lockdep_violations() == 0);
    CHECK(finte_lockdep_locks() > 0);
    CHECK(finte_lockdep_acquisitions() > 0);
}

static uint64_t g_sleep_elapsed;
static int g_slept;

static void sleeper_program(fflow_t *f)
{
    uint64_t t0 = hal_now_ns();
    fx_sleep_ns(f, 2 * 1000 * 1000);
    g_sleep_elapsed = hal_now_ns() - t0;
    g_slept = 1;
}

static const fprogram_t p_sleeper = { "sleeper", sleeper_program, 4096 };

static void test_sleep(void)
{
    g_slept = 0;
    g_sleep_elapsed = 0;
    fhandle_t h = finte_flow_create("sleeper", &p_sleeper, 4096,
                                    FINTE_PERSONA_NATIVE);
    CHECK(h != FINTE_HANDLE_NONE);
    CHECK_OK(finte_flow_start(h));
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_slept == 1);
    CHECK(g_sleep_elapsed >= 1000000ull);
}

static int g_yields;

static void yielder_program(fflow_t *f)
{
    for (int i = 0; i < 10; i++) {
        g_yields++;
        fx_yield(f);
    }
}

static const fprogram_t p_yielder = { "yielder", yielder_program, 48 };

static void test_fuel(void)
{
    g_yields = 0;
    fhandle_t h = finte_flow_create("yielder", &p_yielder, 48,
                                    FINTE_PERSONA_NATIVE);
    CHECK(h != FINTE_HANDLE_NONE);
    CHECK_OK(finte_flow_start(h));
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_yields == 10);
    fstats_t s = finte_get_stats();
    CHECK(s.epochs >= 1);
    CHECK(s.fuel_burned >= 48);
}

static int g_target_done;
static int g_wait_done;

static void wait_target_program(fflow_t *f)
{
    fx_yield(f);
    fx_yield(f);
    g_target_done = 1;
}

static void wait_waiter_program(fflow_t *f)
{
    CHECK_OK(fx_flow_wait(f, 0));
    g_wait_done = 1;
}

static const fprogram_t p_wait_target = { "wait-target", wait_target_program, 4096 };
static const fprogram_t p_wait_waiter = { "wait-waiter", wait_waiter_program, 4096 };

static void test_flow_wait(void)
{
    g_target_done = 0;
    g_wait_done = 0;
    fhandle_t th = finte_flow_create("target", &p_wait_target, 4096,
                                     FINTE_PERSONA_NATIVE);
    fhandle_t wh = finte_flow_create("waiter", &p_wait_waiter, 4096,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *target = finte_flow_lookup(th);
    fflow_t *waiter = finte_flow_lookup(wh);
    CHECK(target != NULL);
    CHECK(waiter != NULL);
    if (!target || !waiter) {
        return;
    }
    CHECK(finte_cap_install(waiter, target->self, FINTE_R_CONTROL) == 0);
    CHECK_OK(finte_flow_start(th));
    CHECK_OK(finte_flow_start(wh));
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_target_done == 1);
    CHECK(g_wait_done == 1);
}

/* ---- Flow execution model: lifecycle, Threads, suspend/cancel, groups ---- */

static void lc_noop_entry(fflow_t *f, void *arg)
{
    (void)f;
    (void)arg;
}

static void lc_noop_prog(fflow_t *f)
{
    (void)f;
}

static const fprogram_t p_lc_noop = { "lc-noop", lc_noop_prog, 64 };

static void test_flow_lifecycle(void)
{
    CHECK(finte_flow_create_mode("bad-mode", &p_lc_noop, 64,
                                 FINTE_PERSONA_NATIVE, 9) ==
          FINTE_HANDLE_NONE);

    fflow_t *holder = flow_with_handle("life-holder", NULL, 1024);
    CHECK(holder != NULL);
    fhandle_t h = finte_flow_create_mode("life", &p_lc_noop, 64,
                                         FINTE_PERSONA_NATIVE,
                                         FINTE_FLOW_MODE_SERIAL);
    fflow_t *f = finte_flow_lookup(h);
    CHECK(h != FINTE_HANDLE_NONE && f != NULL);
    if (!holder || !f) {
        return;
    }
    CHECK(finte_cap_install(holder, h, FINTE_R_CONTROL) >= 0);
    CHECK(f->state == FINTE_FLOW_CREATED);
    CHECK(f->mode == FINTE_FLOW_MODE_SERIAL);
    CHECK(f->thread_count == 1);
    CHECK(f->thread && f->thread->state == FINTE_THREAD_CREATED);
    CHECK(!finte_flow_alive(h));

    CHECK_ERR(finte_flow_start(FINTE_HANDLE_NONE), FINTE_ERR_NOENT);
    CHECK_ERR(finte_flow_suspend(FINTE_HANDLE_NONE), FINTE_ERR_NOENT);
    CHECK_ERR(finte_flow_resume(FINTE_HANDLE_NONE), FINTE_ERR_NOENT);
    CHECK_ERR(finte_flow_terminate(FINTE_HANDLE_NONE, 1), FINTE_ERR_NOENT);
    CHECK_ERR(finte_flow_thread_create(FINTE_HANDLE_NONE, "x",
                                       lc_noop_entry, NULL, 0, 0, NULL),
              FINTE_ERR_NOENT);

    /* Suspend/resume legal before start; duplicate transitions are rejected. */
    CHECK_OK(finte_flow_suspend(h));
    CHECK(f->state == FINTE_FLOW_SUSPENDED && f->suspended);
    CHECK_ERR(finte_flow_suspend(h), FINTE_ERR_STATE);
    CHECK_OK(finte_flow_resume(h));
    CHECK(f->state == FINTE_FLOW_CREATED && !f->suspended);
    CHECK_ERR(finte_flow_resume(h), FINTE_ERR_STATE);

    CHECK_ERR(finte_flow_thread_create(h, "bad", NULL, NULL, 0, 0, NULL),
              FINTE_ERR_INVAL);
    uint32_t id = 0;
    CHECK_OK(finte_flow_thread_create(h, "w", lc_noop_entry, NULL, 0, 0,
                                      &id));
    CHECK(id == 2);
    CHECK(f->thread_count == 2);
    for (uint32_t i = f->thread_count; i < FINTE_MAX_FLOW_THREADS; i++) {
        CHECK_OK(finte_flow_thread_create(h, "w", lc_noop_entry, NULL, 0, 0,
                                          NULL));
    }
    CHECK(f->thread_count == FINTE_MAX_FLOW_THREADS);
    CHECK_ERR(finte_flow_thread_create(h, "w", lc_noop_entry, NULL, 0, 0,
                                       NULL),
              FINTE_ERR_LIMIT);
    int code = -1;
    CHECK_ERR(finte_flow_thread_join(h, 2, &code), FINTE_ERR_STATE);
    CHECK_ERR(finte_flow_thread_join(h, 0, &code), FINTE_ERR_NOENT);
    CHECK_ERR(finte_flow_thread_join(h, 99, &code), FINTE_ERR_NOENT);

    CHECK_OK(finte_flow_start(h));
    CHECK(f->state == FINTE_FLOW_READY);
    CHECK_ERR(finte_flow_start(h), FINTE_ERR_STATE);
    CHECK_OK(finte_flow_suspend(h));
    CHECK(f->state == FINTE_FLOW_SUSPENDED);
    for (uint32_t i = 0; i < FINTE_MAX_FLOW_THREADS; i++) {
        CHECK(f->threads[i] &&
              f->threads[i]->state == FINTE_THREAD_SUSPENDED);
    }
    CHECK_OK(finte_flow_resume(h));
    CHECK(f->state == FINTE_FLOW_READY);
    CHECK_OK(finte_flow_terminate(h, 9));
    CHECK(f->state == FINTE_FLOW_TERMINATING);
    finte_run();
    CHECK(f->state == FINTE_FLOW_DEAD);
    CHECK(f->exit_code == 9);
    CHECK(!finte_flow_alive(h));
    CHECK_ERR(finte_flow_start(h), FINTE_ERR_STATE);
    CHECK_ERR(finte_flow_suspend(h), FINTE_ERR_STATE);
    CHECK_ERR(finte_flow_resume(h), FINTE_ERR_STATE);
    CHECK_ERR(finte_flow_terminate(h, 1), FINTE_ERR_STATE);
    CHECK_OK(finte_flow_thread_join(h, 1, &code));
    CHECK(code == 9);
    CHECK_OK(finte_flow_thread_join(h, 2, &code));
    CHECK(code == 9);
    CHECK_ERR(finte_flow_thread_join(h, 99, &code), FINTE_ERR_NOENT);

    /* Terminating an unstarted Flow is immediate and drops capabilities. */
    fhandle_t ch = finte_channel_create("lc-cap", 2);
    fhandle_t h2 = finte_flow_create("life-unstarted", &p_lc_noop, 64,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *f2 = finte_flow_lookup(h2);
    CHECK(ch != FINTE_HANDLE_NONE && h2 != FINTE_HANDLE_NONE && f2);
    if (f2) {
        CHECK(finte_cap_install(f2, ch, FINTE_R_SEND) == 0);
        CHECK_OK(finte_flow_thread_create(h2, "w", lc_noop_entry, NULL, 0, 0,
                                          NULL));
        CHECK_OK(finte_flow_terminate(h2, 7));
        CHECK(f2->state == FINTE_FLOW_DEAD);
        CHECK(f2->exit_code == 7);
        CHECK(finte_cap_table_count(f2) == 0);
        CHECK(f2->thread_count == 0);
        CHECK(f2->thread == NULL);
        CHECK(finte_node_type(ch) == FINTE_NODE_FREE);
        CHECK(!finte_flow_alive(h2));
        CHECK_ERR(finte_flow_start(h2), FINTE_ERR_STATE);
        CHECK_ERR(finte_flow_suspend(h2), FINTE_ERR_STATE);
        CHECK_ERR(finte_flow_resume(h2), FINTE_ERR_STATE);
        CHECK_ERR(finte_flow_terminate(h2, 1), FINTE_ERR_STATE);
        CHECK_OK(finte_flow_thread_join(h2, 1, &code));
        CHECK(code == 7);
        CHECK_OK(finte_flow_thread_join(h2, 2, &code));
        CHECK(code == 7);
    }

    /* A Flow suspended before start remains suspended across boot/start and
     * resumes normally on request. */
    fhandle_t h3 = finte_flow_create("life-suspend-start", &p_lc_noop, 64,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *f3 = finte_flow_lookup(h3);
    CHECK(f3 != NULL);
    if (f3) {
        CHECK_OK(finte_flow_suspend(h3));
        CHECK_OK(finte_flow_start(h3));
        CHECK(f3->state == FINTE_FLOW_SUSPENDED);
        finte_run();
        CHECK(f3->state == FINTE_FLOW_SUSPENDED);
        CHECK_OK(finte_flow_resume(h3));
        CHECK(f3->state == FINTE_FLOW_READY);
        finte_run();
        CHECK(f3->state == FINTE_FLOW_DEAD);
        CHECK(f3->exit_code == 0);
        CHECK(!finte_flow_alive(h3));
    }
}

struct th_worker_arg {
    int serial_check;
    int exit_code;
};

static volatile int g_th_running;
static volatile int g_th_max_running;
static volatile int g_th_violations;
static volatile int g_th_done;
static volatile int g_th_runs;
static volatile int g_th_cap_ok;
static volatile int g_priv_stage;
static volatile int g_priv_child_ok;
static volatile int g_priv_child_done;
static volatile int g_priv_parent_ok;
static fhandle_t g_priv_file_a;
static fhandle_t g_priv_file_b;
static int g_priv_slot_a;
static int g_priv_parent_slot_b;

static void th_priv_primary_prog(fflow_t *f)
{
    for (int i = 0; i < 500 &&
                    __atomic_load_n(&g_priv_stage, __ATOMIC_SEQ_CST) < 1;
         i++) {
        fx_yield(f);
    }
    int ok = __atomic_load_n(&g_priv_stage, __ATOMIC_SEQ_CST) == 1;
    fcap_t c;
    ok = ok && finte_cap_check(f, (uint16_t)g_priv_slot_a, FINTE_R_READ,
                               &c) == 0 &&
         c.handle == g_priv_file_a;
    int slot_b = finte_cap_install(f, g_priv_file_b, FINTE_R_READ);
    g_priv_parent_slot_b = slot_b;
    ok = ok && slot_b == g_priv_slot_a + 1;
    __atomic_store_n(&g_priv_stage, 2, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_priv_parent_ok, ok, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 500 &&
                    __atomic_load_n(&g_priv_child_done, __ATOMIC_SEQ_CST) == 0;
         i++) {
        fx_yield(f);
    }
}

static const fprogram_t p_th_priv = { "th-priv", th_priv_primary_prog, 4096 };

struct th_priv_arg {
    fhandle_t file_a;
    fhandle_t file_b;
    int slot;
};

static void th_priv_worker_entry(fflow_t *f, void *arg)
{
    struct th_priv_arg *a = (struct th_priv_arg *)arg;
    fcap_t c;
    int ok = finte_cap_check(f, (uint16_t)a->slot, FINTE_R_READ, &c) == 0 &&
             c.handle == a->file_a;
    int dropped = finte_cap_drop_index(f, (uint16_t)a->slot) == 0;
    int slot = finte_cap_install(f, a->file_b, FINTE_R_READ);
    ok = ok && dropped && slot == a->slot;
    if (slot >= 0) {
        ok = ok && finte_cap_check(f, (uint16_t)slot, FINTE_R_READ, &c) == 0 &&
             c.handle == a->file_b;
    }
    __atomic_store_n(&g_priv_stage, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 500 &&
                    __atomic_load_n(&g_priv_stage, __ATOMIC_SEQ_CST) < 2;
         i++) {
        fx_yield(f);
    }
    ok = ok && finte_cap_check(f, (uint16_t)(g_priv_slot_a + 1), 0, &c) ==
                   FINTE_ERR_NOENT;
    __atomic_store_n(&g_priv_child_ok, ok, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_priv_child_done, 1, __ATOMIC_SEQ_CST);
}

static void th_work(fflow_t *f, int serial_check, int exit_code)
{
    for (int i = 0; i < 3; i++) {
        int r = __atomic_add_fetch(&g_th_running, 1, __ATOMIC_SEQ_CST);
        int m = __atomic_load_n(&g_th_max_running, __ATOMIC_SEQ_CST);
        while (r > m &&
               !__atomic_compare_exchange_n(&g_th_max_running, &m, r, 0,
                                            __ATOMIC_SEQ_CST,
                                            __ATOMIC_SEQ_CST)) {
        }
        if (serial_check && r > 1) {
            __atomic_add_fetch(&g_th_violations, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&g_th_runs, 1, __ATOMIC_SEQ_CST);
        if (serial_check) {
            __atomic_sub_fetch(&g_th_running, 1, __ATOMIC_SEQ_CST);
            fx_yield(f);
        } else {
            fx_yield(f);
            __atomic_sub_fetch(&g_th_running, 1, __ATOMIC_SEQ_CST);
        }
    }
    __atomic_add_fetch(&g_th_done, 1, __ATOMIC_SEQ_CST);
    if (exit_code) {
        finte_flow_exit(f, exit_code);
    }
}

static void th_secondary_entry(fflow_t *f, void *arg)
{
    struct th_worker_arg *a = (struct th_worker_arg *)arg;
    th_work(f, a ? a->serial_check : 0, a ? a->exit_code : 0);
}

static void th_primary_prog(fflow_t *f)
{
    th_work(f, 0, 0);
}

static const fprogram_t p_th_primary = { "th-primary", th_primary_prog, 4096 };

static fhandle_t g_th_target;
static int g_th_join_status[4];
static int g_th_join_code[4];
static int g_th_self_join_status;
static int g_th_bad_join_status;

static void th_join_controller(fflow_t *f)
{
    int code = -1;
    fret_t r = finte_flow_thread_join(g_th_target, 1, &code);
    g_th_join_status[0] = r.status;
    g_th_join_code[0] = code;
    r = finte_flow_thread_join(g_th_target, 2, &code);
    g_th_join_status[1] = r.status;
    g_th_join_code[1] = code;
    r = finte_flow_thread_join(g_th_target, 3, &code);
    g_th_join_status[2] = r.status;
    g_th_join_code[2] = code;
    r = finte_flow_thread_join(g_th_target, 2, &code);
    g_th_join_status[3] = r.status;
    g_th_join_code[3] = code;
    g_th_self_join_status =
        finte_flow_thread_join(finte_flow_handle(f), 1, &code).status;
    g_th_bad_join_status =
        finte_flow_thread_join(g_th_target, 99, &code).status;
}

static const fprogram_t p_th_join = { "th-join", th_join_controller, 4096 };

static void th_cap_prog(fflow_t *f)
{
    char buf[8];
    finte_memset(buf, 0, sizeof(buf));
    if (!finte_failed(fx_file_read(f, 0, 0, buf, 6)) &&
        finte_memcmp(buf, "SHARED", 6) == 0) {
        __atomic_add_fetch(&g_th_cap_ok, 1, __ATOMIC_SEQ_CST);
    }
}

static void th_cap_entry(fflow_t *f, void *arg)
{
    (void)arg;
    th_cap_prog(f);
}

static const fprogram_t p_th_cap = { "th-cap", th_cap_prog, 4096 };

struct th_restrict_arg {
    fhandle_t file;
    int ok;
};

static void th_restrict_entry(fflow_t *f, void *arg)
{
    struct th_restrict_arg *a = (struct th_restrict_arg *)arg;
    fcap_t c;
    int ok = 1;
    if (finte_cap_check(f, 0, FINTE_R_READ, &c) != 0 ||
        c.rights != FINTE_R_READ) {
        ok = 0;
    }
    if (finte_cap_check(f, 0, FINTE_R_WRITE, &c) != FINTE_ERR_PERM ||
        finte_cap_check(f, 1, 0, &c) != FINTE_ERR_PERM ||
        finte_cap_thread_slot_ok(f, 1) ||
        finte_cap_thread_rights(f, FINTE_R_ALL) != FINTE_R_READ) {
        ok = 0;
    }
    if (finte_cap_install(f, a->file, FINTE_R_WRITE) != FINTE_ERR_PERM) {
        ok = 0;
    }
    int slot = finte_cap_install(f, a->file,
                                 FINTE_R_READ | FINTE_R_WRITE);
    fthread_t *ct = finte_cap_target_thread(f);
    if (!ct || slot != 2 || ct->caps[2].rights != FINTE_R_READ ||
        finte_cap_check(f, 2, FINTE_R_READ, &c) != 0 ||
        c.rights != FINTE_R_READ ||
        finte_cap_check(f, 2, FINTE_R_WRITE, &c) != FINTE_ERR_PERM) {
        ok = 0;
    }
    int changed = finte_cap_mask_type(f, FINTE_NODE_FILE, 0);
    if (!ct || changed != 2 || ct->caps[0].rights != 0 ||
        ct->caps[1].rights != FINTE_R_READ || ct->caps[2].rights != 0) {
        ok = 0;
    }
    a->ok = ok;
}

static volatile int g_fuel_threads_done;

static void fuel_worker_prog(fflow_t *f)
{
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    __atomic_add_fetch(&g_fuel_threads_done, 1, __ATOMIC_SEQ_CST);
}

static void fuel_worker_entry(fflow_t *f, void *arg)
{
    (void)arg;
    fuel_worker_prog(f);
}

static const fprogram_t p_fuel_worker = { "fuel-worker", fuel_worker_prog,
                                          24 };

static void test_flow_threads(void)
{
    /* Serial mode: two secondary Threads and a trivial primary. At most one
     * Thread executes at a time, even across yields. */
    g_th_running = 0;
    g_th_max_running = 0;
    g_th_violations = 0;
    g_th_done = 0;
    g_th_runs = 0;
    g_th_self_join_status = FINTE_OK;
    g_th_bad_join_status = FINTE_OK;
    for (int i = 0; i < 4; i++) {
        g_th_join_status[i] = -1;
        g_th_join_code[i] = -1;
    }
    fhandle_t th = finte_flow_create_mode("serial-flow", NULL, 4096,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_SERIAL);
    fhandle_t ctrl = finte_flow_create("th-join-ctrl", &p_th_join, 4096,
                                       FINTE_PERSONA_NATIVE);
    fflow_t *tf = finte_flow_lookup(th);
    fflow_t *cf = finte_flow_lookup(ctrl);
    CHECK(th != FINTE_HANDLE_NONE && ctrl != FINTE_HANDLE_NONE &&
          tf != NULL && cf != NULL);
    if (tf && cf) {
        static struct th_worker_arg a0 = { 1, 0 };
        static struct th_worker_arg a1 = { 1, 7 };
        CHECK(finte_cap_install(cf, th, FINTE_R_CONTROL) == 0);
        uint32_t id0 = 0, id1 = 0;
        CHECK_OK(finte_flow_thread_create(th, "w0", th_secondary_entry, &a0,
                                          0, 0, &id0));
        CHECK_OK(finte_flow_thread_create(th, "w1", th_secondary_entry, &a1,
                                          0, 0, &id1));
        CHECK(id0 == 2 && id1 == 3);
        CHECK(tf->thread_count == 3);
        g_th_target = th;
        CHECK_OK(finte_flow_start(th));
        CHECK_OK(finte_flow_start(ctrl));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_th_done == 2);
        CHECK(g_th_runs == 6);
        CHECK(g_th_violations == 0);
        CHECK(g_th_max_running == 1);
        CHECK(g_th_join_status[0] == FINTE_OK && g_th_join_code[0] == 0);
        CHECK(g_th_join_status[1] == FINTE_OK && g_th_join_code[1] == 0);
        CHECK(g_th_join_status[2] == FINTE_OK && g_th_join_code[2] == 7);
        CHECK(g_th_join_status[3] == FINTE_OK && g_th_join_code[3] == 0);
        CHECK(g_th_self_join_status == FINTE_ERR_DEADLOCK);
        CHECK(g_th_bad_join_status == FINTE_ERR_NOENT);
        CHECK(tf->state == FINTE_FLOW_DEAD);
        CHECK(!finte_flow_alive(th));
    }

    /* Parallel mode: Threads overlap at yield boundaries and share both the
     * Flow's capability table and Fuel accounting. */
    finte_reset();
    g_th_running = 0;
    g_th_max_running = 0;
    g_th_violations = 0;
    g_th_done = 0;
    g_th_runs = 0;
    g_th_cap_ok = 0;
    fhandle_t ph = finte_flow_create_mode("parallel-flow", &p_th_primary, 4096,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_PARALLEL);
    fflow_t *pf = finte_flow_lookup(ph);
    CHECK(ph != FINTE_HANDLE_NONE && pf != NULL);
    if (pf) {
        static struct th_worker_arg pa0 = { 0, 0 };
        static struct th_worker_arg pa1 = { 0, 0 };
        CHECK_OK(finte_flow_thread_create(ph, "pw0", th_secondary_entry, &pa0,
                                          0, 0, NULL));
        CHECK_OK(finte_flow_thread_create(ph, "pw1", th_secondary_entry, &pa1,
                                          0, 0, NULL));
        CHECK(pf->mode == FINTE_FLOW_MODE_PARALLEL);
        CHECK(pf->thread_count == 3);
        CHECK_OK(finte_flow_start(ph));
        finte_run();
        CHECK(g_th_done == 3);
        CHECK(g_th_runs == 9);
        CHECK(g_th_max_running >= 2);
        CHECK(g_th_violations == 0);
    }

    /* Private per-Thread tables inherit copies: creating a Thread grants
     * nothing extra and every Thread sees the installed file capability. */
    finte_reset();
    g_th_cap_ok = 0;
    fhandle_t file = finte_file_create("shared.txt", "SHARED", 6);
    fhandle_t caph = finte_flow_create_mode("cap-flow", &p_th_cap, 4096,
                                            FINTE_PERSONA_NATIVE,
                                            FINTE_FLOW_MODE_PARALLEL);
    fflow_t *capf = finte_flow_lookup(caph);
    CHECK(file != FINTE_HANDLE_NONE && caph != FINTE_HANDLE_NONE &&
          capf != NULL);
    if (capf) {
        CHECK(finte_cap_install(capf, file, FINTE_R_READ) == 0);
        CHECK(finte_cap_table_count(capf) == 1);
        CHECK_OK(finte_flow_thread_create(caph, "cap-w", th_cap_entry, NULL,
                                          0, 0, NULL));
        CHECK(finte_cap_table_count(capf) == 1);
        CHECK_OK(finte_flow_start(caph));
        finte_run();
        CHECK(g_th_cap_ok == 2);
    }

    /* Per-Thread capability restrictions narrow slot visibility and rights
     * ceilings, apply to derived installs/masking, and deny hidden slots. */
    finte_reset();
    g_th_cap_ok = 0;
    fhandle_t rfile = finte_file_create("restricted.txt", "RESTRICT", 8);
    fhandle_t rh = finte_flow_create_mode("cap-restrict", &p_th_cap, 4096,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_PARALLEL);
    fflow_t *rf = finte_flow_lookup(rh);
    CHECK(rfile != FINTE_HANDLE_NONE && rh != FINTE_HANDLE_NONE &&
          rf != NULL);
    if (rf) {
        CHECK(finte_cap_install(rf, rfile, FINTE_R_READ | FINTE_R_WRITE) ==
              0);
        CHECK(finte_cap_install(rf, rfile, FINTE_R_READ) == 1);
        static struct th_restrict_arg rarg;
        rarg.file = rfile;
        rarg.ok = 0;
        CHECK_ERR(finte_flow_thread_create_restricted(
                      rh, "bad-res", th_restrict_entry, &rarg, 0, 0,
                      FINTE_CAP_SLOTS_ALL, 0x4000u, NULL),
                  FINTE_ERR_INVAL);
        uint32_t rid = 0;
        CHECK_OK(finte_flow_thread_create_restricted(
            rh, "res-w", th_restrict_entry, &rarg, 0, 0,
            (1u << 0) | (1u << 2), FINTE_R_READ, &rid));
        CHECK(rid == 2 && rf->thread_count == 2);
        CHECK_OK(finte_flow_start(rh));
        finte_run();
        CHECK(rarg.ok == 1);
        CHECK(rf->state == FINTE_FLOW_DEAD);
    }

    /* Private per-Thread capability tables: a new Thread gets a copy, and
     * drops/installs in either Thread stay local to that Thread. */
    finte_reset();
    g_priv_stage = 0;
    g_priv_child_ok = 0;
    g_priv_child_done = 0;
    g_priv_parent_ok = 0;
    g_priv_parent_slot_b = -1;
    g_priv_file_a = finte_file_create("priv-a.txt", "PRIV-A", 6);
    g_priv_file_b = finte_file_create("priv-b.txt", "PRIV-B", 6);
    fhandle_t priv_h = finte_flow_create_mode("cap-private", &p_th_priv, 4096,
                                              FINTE_PERSONA_NATIVE,
                                              FINTE_FLOW_MODE_PARALLEL);
    fflow_t *priv_f = finte_flow_lookup(priv_h);
    CHECK(g_priv_file_a != FINTE_HANDLE_NONE &&
          g_priv_file_b != FINTE_HANDLE_NONE &&
          priv_h != FINTE_HANDLE_NONE && priv_f != NULL);
    if (priv_f) {
        g_priv_slot_a =
            finte_cap_install(priv_f, g_priv_file_a, FINTE_R_READ);
        CHECK(g_priv_slot_a == 0);
        static struct th_priv_arg parg;
        parg.file_a = g_priv_file_a;
        parg.file_b = g_priv_file_b;
        parg.slot = g_priv_slot_a;
        CHECK_OK(finte_flow_thread_create(priv_h, "priv-w",
                                          th_priv_worker_entry, &parg, 0, 0,
                                          NULL));
        CHECK_OK(finte_flow_start(priv_h));
        finte_run();
        CHECK(g_priv_parent_ok == 1 && g_priv_child_ok == 1);
        CHECK(g_priv_parent_slot_b == g_priv_slot_a + 1);
        CHECK(priv_f->state == FINTE_FLOW_DEAD);
        CHECK(finte_node_type(g_priv_file_a) == FINTE_NODE_FREE);
        CHECK(finte_node_type(g_priv_file_b) == FINTE_NODE_FREE);
    }

    /* Shared Fuel: two parallel Threads share one budget. With a 24-unit
     * budget every dispatch burns 24 units and epochs refill the Flow. */
    finte_reset();
    g_fuel_threads_done = 0;
    uint64_t burned0 = finte_get_stats().fuel_burned;
    fhandle_t fh = finte_flow_create_mode("fuel-flow", &p_fuel_worker, 24,
                                          FINTE_PERSONA_NATIVE,
                                          FINTE_FLOW_MODE_PARALLEL);
    fflow_t *ff = finte_flow_lookup(fh);
    CHECK(fh != FINTE_HANDLE_NONE && ff != NULL);
    if (ff) {
        CHECK_OK(finte_flow_thread_create(fh, "fuel-w", fuel_worker_entry,
                                          NULL, 0, 0, NULL));
        CHECK(ff->thread_count == 2);
        CHECK(ff->fuel_max == 24 && ff->fuel == 24);
        CHECK_OK(finte_flow_start(fh));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_fuel_threads_done == 2);
        CHECK(ff->stats.slices == 10);
        CHECK(ff->stats.fuel_used == 240);
        CHECK(finte_get_stats().fuel_burned - burned0 == 240);
        CHECK(finte_get_stats().epochs >= 9);
        CHECK(ff->state == FINTE_FLOW_DEAD);
    }
}

static volatile int g_sp_counter;
static volatile int g_sp_finished;
static fhandle_t g_sp_handle;
static int g_sp_suspend_status;
static int g_sp_suspend_state;
static int g_sp_suspend_flag;
static int g_sp_double_suspend_status;
static int g_sp_frozen_ok;
static int g_sp_resume_status;
static int g_sp_join_status;
static int g_sp_join_code;
static int g_sp_final_state;

static void sp_target_prog(fflow_t *f)
{
    for (int i = 0; i < 40; i++) {
        __atomic_add_fetch(&g_sp_counter, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
    __atomic_store_n(&g_sp_finished, 1, __ATOMIC_SEQ_CST);
}

static const fprogram_t p_sp_target = { "sp-target", sp_target_prog, 4096 };

static void sp_controller_prog(fflow_t *f)
{
    for (int i = 0; i < 200 &&
                    __atomic_load_n(&g_sp_counter, __ATOMIC_SEQ_CST) < 2;
         i++) {
        fx_yield(f);
    }
    int before = __atomic_load_n(&g_sp_counter, __ATOMIC_SEQ_CST);
    g_sp_suspend_status = finte_flow_suspend(g_sp_handle).status;
    fflow_t *tf = finte_flow_lookup(g_sp_handle);
    g_sp_suspend_state = tf ? (int)tf->state : -1;
    g_sp_suspend_flag = tf ? (int)tf->suspended : -1;
    g_sp_double_suspend_status = finte_flow_suspend(g_sp_handle).status;
    for (int i = 0; i < 5; i++) {
        fx_yield(f);
    }
    g_sp_frozen_ok =
        __atomic_load_n(&g_sp_counter, __ATOMIC_SEQ_CST) == before;
    g_sp_resume_status = finte_flow_resume(g_sp_handle).status;
    int code = -1;
    g_sp_join_status = finte_flow_thread_join(g_sp_handle, 1, &code).status;
    g_sp_join_code = code;
    fflow_t *tf2 = finte_flow_lookup(g_sp_handle);
    g_sp_final_state = tf2 ? (int)tf2->state : -1;
}

static const fprogram_t p_sp_ctrl = { "sp-ctrl", sp_controller_prog, 8192 };

static volatile int g_bw_got;
static volatile int g_bw_done;
static fhandle_t g_bw_handle;
static uint16_t g_bw_send_cap;
static int g_bw_pre_state;
static int g_bw_suspend_status;
static int g_bw_suspend_state;
static int g_bw_send_status;
static int g_bw_still_zero;
static int g_bw_resume_status;
static int g_bw_join_status;
static int g_bw_join_code;
static uint64_t g_bw_got_val;
static int g_bw_final_state;

static void bw_target_prog(fflow_t *f)
{
    fmsg_t m;
    fret_t r = fx_recv(f, 0, &m);
    if (!finte_failed(r)) {
        uint64_t v = 0;
        finte_memcpy(&v, m.data, sizeof(v));
        __atomic_store_n(&g_bw_got, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&g_bw_got_val, v, __ATOMIC_SEQ_CST);
    }
    __atomic_store_n(&g_bw_done, 1, __ATOMIC_SEQ_CST);
}

static const fprogram_t p_bw_target = { "bw-target", bw_target_prog, 4096 };

static void bw_controller_prog(fflow_t *f)
{
    for (int i = 0; i < 100; i++) {
        fflow_t *tf = finte_flow_lookup(g_bw_handle);
        if (tf && tf->state == FINTE_FLOW_BLOCKED) {
            break;
        }
        fx_yield(f);
    }
    fflow_t *tf = finte_flow_lookup(g_bw_handle);
    g_bw_pre_state = tf ? (int)tf->state : -1;
    g_bw_suspend_status = finte_flow_suspend(g_bw_handle).status;
    fflow_t *tf2 = finte_flow_lookup(g_bw_handle);
    g_bw_suspend_state = tf2 ? (int)tf2->state : -1;
    uint64_t val = 0xABCDEF1234567890ull;
    g_bw_send_status =
        fx_try_send(f, g_bw_send_cap, 7, &val, sizeof(val)).status;
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    g_bw_still_zero = __atomic_load_n(&g_bw_got, __ATOMIC_SEQ_CST) == 0;
    g_bw_resume_status = finte_flow_resume(g_bw_handle).status;
    int code = -1;
    g_bw_join_status = finte_flow_thread_join(g_bw_handle, 1, &code).status;
    g_bw_join_code = code;
    fflow_t *tf3 = finte_flow_lookup(g_bw_handle);
    g_bw_final_state = tf3 ? (int)tf3->state : -1;
}

static const fprogram_t p_bw_ctrl = { "bw-ctrl", bw_controller_prog, 8192 };

static volatile int g_tm_counter;
static volatile int g_tm_waiter_done;
static fhandle_t g_tm_handle;
static fflow_t *g_tm_target_flow;
static int g_tm_term_status;
static int g_tm_state;
static int g_tm_running;
static int g_tm_caps;
static int g_tm_frozen;
static int g_tm_join_status;
static int g_tm_join_code;
static int g_tm_waiter_ok;

static void tm_target_prog(fflow_t *f)
{
    for (int i = 0; i < 200; i++) {
        __atomic_add_fetch(&g_tm_counter, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static const fprogram_t p_tm_target = { "tm-target", tm_target_prog, 8192 };

static void tm_waiter_prog(fflow_t *f)
{
    finte_flow_wait_for(f, g_tm_target_flow);
    __atomic_store_n(&g_tm_waiter_done, 1, __ATOMIC_SEQ_CST);
}

static const fprogram_t p_tm_waiter = { "tm-waiter", tm_waiter_prog, 4096 };

static void tm_controller_prog(fflow_t *f)
{
    for (int i = 0; i < 200 &&
                    __atomic_load_n(&g_tm_counter, __ATOMIC_SEQ_CST) < 2;
         i++) {
        fx_yield(f);
    }
    g_tm_term_status = finte_flow_terminate(g_tm_handle, 42).status;
    fflow_t *tf = finte_flow_lookup(g_tm_handle);
    g_tm_state = tf ? (int)tf->state : -1;
    g_tm_running = tf ? (int)tf->running_threads : -1;
    g_tm_caps = tf ? (int)finte_cap_table_count(tf) : -1;
    int before = __atomic_load_n(&g_tm_counter, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    g_tm_frozen =
        __atomic_load_n(&g_tm_counter, __ATOMIC_SEQ_CST) == before &&
        before < 200;
    int code = -1;
    g_tm_join_status = finte_flow_thread_join(g_tm_handle, 1, &code).status;
    g_tm_join_code = code;
    for (int i = 0; i < 100 && !g_tm_waiter_done; i++) {
        fx_yield(f);
    }
    g_tm_waiter_ok = __atomic_load_n(&g_tm_waiter_done, __ATOMIC_SEQ_CST);
}

static const fprogram_t p_tm_ctrl = { "tm-ctrl", tm_controller_prog, 8192 };

static volatile int g_ft_primary_iters;
static fhandle_t g_ft_handle;
static int g_ft_join1_status;
static int g_ft_join2_status;
static int g_ft_join1_code;
static int g_ft_join2_code;
static int g_ft_state;
static int g_ft_exit;
static int g_ft_done;

static void ft_primary_prog(fflow_t *f)
{
    for (int i = 0; i < 100; i++) {
        __atomic_add_fetch(&g_ft_primary_iters, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static void ft_secondary_entry(fflow_t *f, void *arg)
{
    (void)arg;
    fx_yield(f);
    finte_flow_terminate(finte_flow_handle(f), 77);
}

static const fprogram_t p_ft_primary = { "ft-primary", ft_primary_prog, 8192 };

static void ft_controller_prog(fflow_t *f)
{
    for (int i = 0; i < 100 && g_ft_primary_iters < 1; i++) {
        fx_yield(f);
    }
    int c1 = -1, c2 = -1;
    g_ft_join1_status =
        finte_flow_thread_join(g_ft_handle, 1, &c1).status;
    g_ft_join2_status =
        finte_flow_thread_join(g_ft_handle, 2, &c2).status;
    g_ft_join1_code = c1;
    g_ft_join2_code = c2;
    fflow_t *tf = finte_flow_lookup(g_ft_handle);
    g_ft_state = tf ? (int)tf->state : -1;
    g_ft_exit = tf ? (int)tf->exit_code : -1;
    g_ft_done = 1;
}

static const fprogram_t p_ft_ctrl = { "ft-ctrl", ft_controller_prog, 8192 };

static void test_flow_suspend_cancel(void)
{
    /* Suspend quiesces runnable Threads; resume continues and join succeeds. */
    g_sp_counter = 0;
    g_sp_finished = 0;
    g_sp_suspend_status = -1;
    g_sp_resume_status = -1;
    g_sp_join_status = -1;
    g_sp_handle = finte_flow_create("sp-target", &p_sp_target, 64,
                                    FINTE_PERSONA_NATIVE);
    fhandle_t sc = finte_flow_create("sp-ctrl", &p_sp_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *sf = finte_flow_lookup(g_sp_handle);
    fflow_t *sctrl = finte_flow_lookup(sc);
    CHECK(g_sp_handle != FINTE_HANDLE_NONE && sc != FINTE_HANDLE_NONE &&
          sf && sctrl);
    if (sf && sctrl) {
        CHECK(finte_cap_install(sctrl, g_sp_handle, FINTE_R_CONTROL) == 0);
        CHECK_OK(finte_flow_start(g_sp_handle));
        CHECK_OK(finte_flow_start(sc));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_sp_suspend_status == FINTE_OK);
        CHECK(g_sp_suspend_state == FINTE_FLOW_SUSPENDED);
        CHECK(g_sp_suspend_flag == 1);
        CHECK(g_sp_double_suspend_status == FINTE_ERR_STATE);
        CHECK(g_sp_frozen_ok);
        CHECK(g_sp_resume_status == FINTE_OK);
        CHECK(g_sp_join_status == FINTE_OK);
        CHECK(g_sp_join_code == 0);
        CHECK(g_sp_final_state == FINTE_FLOW_DEAD);
        CHECK(g_sp_counter == 40);
        CHECK(g_sp_finished == 1);
    }

    /* Suspend a Channel-blocked Flow, queue a message while suspended, and
     * verify it is delivered only after resume. */
    finte_reset();
    g_bw_got = 0;
    g_bw_done = 0;
    g_bw_join_status = -1;
    fhandle_t ch = finte_channel_create("bw-chan", 2);
    g_bw_handle = finte_flow_create("bw-target", &p_bw_target, 64,
                                    FINTE_PERSONA_NATIVE);
    fhandle_t bc = finte_flow_create("bw-ctrl", &p_bw_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *bf = finte_flow_lookup(g_bw_handle);
    fflow_t *bctrl = finte_flow_lookup(bc);
    CHECK(ch != FINTE_HANDLE_NONE && g_bw_handle != FINTE_HANDLE_NONE &&
          bc != FINTE_HANDLE_NONE && bf && bctrl);
    if (bf && bctrl) {
        CHECK(finte_cap_install(bctrl, g_bw_handle, FINTE_R_CONTROL) == 0);
        g_bw_send_cap = (uint16_t)finte_cap_install(bctrl, ch, FINTE_R_SEND);
        CHECK(g_bw_send_cap == 1);
        CHECK(finte_cap_install(bf, ch, FINTE_R_RECV) == 0);
        CHECK_OK(finte_flow_start(g_bw_handle));
        CHECK_OK(finte_flow_start(bc));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_bw_pre_state == FINTE_FLOW_BLOCKED);
        CHECK(g_bw_suspend_status == FINTE_OK);
        CHECK(g_bw_suspend_state == FINTE_FLOW_SUSPENDED);
        CHECK(g_bw_send_status == FINTE_OK);
        CHECK(g_bw_still_zero);
        CHECK(g_bw_resume_status == FINTE_OK);
        CHECK(g_bw_join_status == FINTE_OK);
        CHECK(g_bw_join_code == 0);
        CHECK(g_bw_final_state == FINTE_FLOW_DEAD);
        CHECK(g_bw_done == 1);
        CHECK(g_bw_got_val == 0xABCDEF1234567890ull);
    }

    /* Terminating a running/ready Flow waits for quiescence, drops caps,
     * wakes Flow waiters, and freezes execution. */
    finte_reset();
    g_tm_counter = 0;
    g_tm_waiter_done = 0;
    g_tm_term_status = -1;
    g_tm_join_status = -1;
    g_tm_handle = finte_flow_create("tm-target", &p_tm_target, 128,
                                    FINTE_PERSONA_NATIVE);
    fhandle_t w = finte_flow_create("tm-waiter", &p_tm_waiter, 4096,
                                    FINTE_PERSONA_NATIVE);
    fhandle_t tc = finte_flow_create("tm-ctrl", &p_tm_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *tf = finte_flow_lookup(g_tm_handle);
    fflow_t *wf = finte_flow_lookup(w);
    fflow_t *tctrl = finte_flow_lookup(tc);
    CHECK(g_tm_handle != FINTE_HANDLE_NONE && w != FINTE_HANDLE_NONE &&
          tc != FINTE_HANDLE_NONE && tf && wf && tctrl);
    if (tf && wf && tctrl) {
        g_tm_target_flow = tf;
        fhandle_t caph = finte_channel_create("tm-cap", 2);
        CHECK(caph != FINTE_HANDLE_NONE);
        CHECK(finte_cap_install(tf, caph, FINTE_R_SEND) == 0);
        CHECK(finte_cap_install(tctrl, g_tm_handle, FINTE_R_CONTROL) == 0);
        CHECK_OK(finte_flow_start(g_tm_handle));
        CHECK_OK(finte_flow_start(w));
        CHECK_OK(finte_flow_start(tc));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_tm_term_status == FINTE_OK);
        CHECK(g_tm_state == FINTE_FLOW_DEAD);
        CHECK(g_tm_running == 0);
        CHECK(g_tm_caps == 0);
        CHECK(g_tm_frozen);
        CHECK(g_tm_join_status == FINTE_OK && g_tm_join_code == 42);
        CHECK(g_tm_waiter_ok == 1);
        CHECK(tf->state == FINTE_FLOW_DEAD && tf->exit_code == 42);
    }

    /* A Thread fault/self-terminate escalates to Flow termination, stops
     * sibling Threads, and reports the termination code to every join. */
    finte_reset();
    g_ft_primary_iters = 0;
    g_ft_done = 0;
    g_ft_handle = finte_flow_create_mode("ft-flow", &p_ft_primary, 128,
                                         FINTE_PERSONA_NATIVE,
                                         FINTE_FLOW_MODE_PARALLEL);
    fhandle_t fc = finte_flow_create("ft-ctrl", &p_ft_ctrl, 8192,
                                     FINTE_PERSONA_NATIVE);
    fflow_t *ftf = finte_flow_lookup(g_ft_handle);
    fflow_t *fctrl = finte_flow_lookup(fc);
    CHECK(g_ft_handle != FINTE_HANDLE_NONE && fc != FINTE_HANDLE_NONE &&
          ftf && fctrl);
    if (ftf && fctrl) {
        CHECK_OK(finte_flow_thread_create(g_ft_handle, "ft-w",
                                          ft_secondary_entry, NULL, 0, 0,
                                          NULL));
        CHECK(finte_cap_install(fctrl, g_ft_handle, FINTE_R_CONTROL) == 0);
        CHECK_OK(finte_flow_start(g_ft_handle));
        CHECK_OK(finte_flow_start(fc));
        finte_run();
        CHECK(finte_run_status() == FINTE_OK);
        CHECK(g_ft_done == 1);
        CHECK(g_ft_join1_status == FINTE_OK && g_ft_join1_code == 77);
        CHECK(g_ft_join2_status == FINTE_OK && g_ft_join2_code == 77);
        CHECK(g_ft_state == FINTE_FLOW_DEAD);
        CHECK(g_ft_exit == 77);
        CHECK(g_ft_primary_iters < 100);
    }
}

static volatile int g_grp_c1;
static volatile int g_grp_c2;
static fhandle_t g_grp_handle;
static fhandle_t g_grp_h1;
static fhandle_t g_grp_h2;
static int g_grp_susp_status;
static int g_grp_susp_states;
static int g_grp_double_susp;
static int g_grp_frozen;
static int g_grp_resume_status;
static int g_grp_join1;
static int g_grp_join2;
static int g_grp_final_states;
static int g_grp_term_status;
static int g_grp_term_status2;
static int g_grp_term_states;
static int g_grp_term_frozen;
static int g_grp_term_joins;

static void grp_target1(fflow_t *f)
{
    for (int i = 0; i < 20; i++) {
        __atomic_add_fetch(&g_grp_c1, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static void grp_target2(fflow_t *f)
{
    for (int i = 0; i < 20; i++) {
        __atomic_add_fetch(&g_grp_c2, 1, __ATOMIC_SEQ_CST);
        fx_yield(f);
    }
}

static const fprogram_t p_grp1 = { "grp1", grp_target1, 4096 };
static const fprogram_t p_grp2 = { "grp2", grp_target2, 4096 };

static void grp_suspend_controller(fflow_t *f)
{
    for (int i = 0; i < 200 &&
                    (g_grp_c1 < 1 || g_grp_c2 < 1);
         i++) {
        fx_yield(f);
    }
    g_grp_susp_status = finte_flow_group_suspend(g_grp_handle).status;
    fflow_t *m1 = finte_flow_lookup(g_grp_h1);
    fflow_t *m2 = finte_flow_lookup(g_grp_h2);
    g_grp_susp_states =
        m1 && m2 && m1->state == FINTE_FLOW_SUSPENDED &&
        m2->state == FINTE_FLOW_SUSPENDED;
    int b1 = g_grp_c1;
    int b2 = g_grp_c2;
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    g_grp_frozen = g_grp_c1 == b1 && g_grp_c2 == b2;
    g_grp_double_susp = finte_flow_group_suspend(g_grp_handle).status;
    g_grp_resume_status = finte_flow_group_resume(g_grp_handle).status;
    int c1 = -1, c2 = -1;
    g_grp_join1 = finte_flow_thread_join(g_grp_h1, 1, &c1).status;
    g_grp_join2 = finte_flow_thread_join(g_grp_h2, 1, &c2).status;
    fflow_t *m1b = finte_flow_lookup(g_grp_h1);
    fflow_t *m2b = finte_flow_lookup(g_grp_h2);
    g_grp_final_states =
        m1b && m2b && m1b->state == FINTE_FLOW_DEAD &&
        m2b->state == FINTE_FLOW_DEAD;
}

static const fprogram_t p_grp_sctrl = { "grp-sctrl", grp_suspend_controller,
                                        8192 };

static void grp_term_controller(fflow_t *f)
{
    for (int i = 0; i < 200 &&
                    (g_grp_c1 < 1 || g_grp_c2 < 1);
         i++) {
        fx_yield(f);
    }
    g_grp_term_status = finte_flow_group_terminate(g_grp_handle, 55).status;
    fflow_t *m1 = finte_flow_lookup(g_grp_h1);
    fflow_t *m2 = finte_flow_lookup(g_grp_h2);
    g_grp_term_states =
        m1 && m2 && m1->state == FINTE_FLOW_DEAD &&
        m2->state == FINTE_FLOW_DEAD && m1->exit_code == 55 &&
        m2->exit_code == 55;
    int b1 = g_grp_c1;
    int b2 = g_grp_c2;
    for (int i = 0; i < 4; i++) {
        fx_yield(f);
    }
    g_grp_term_frozen =
        g_grp_c1 == b1 && g_grp_c2 == b2 && b1 < 20 && b2 < 20;
    g_grp_term_status2 = finte_flow_group_terminate(g_grp_handle, 55).status;
    int c1 = -1, c2 = -1;
    fret_t r1 = finte_flow_thread_join(g_grp_h1, 1, &c1);
    fret_t r2 = finte_flow_thread_join(g_grp_h2, 1, &c2);
    g_grp_term_joins =
        !finte_failed(r1) && !finte_failed(r2) && c1 == 55 && c2 == 55;
}

static const fprogram_t p_grp_tctrl = { "grp-tctrl", grp_term_controller,
                                        8192 };

static void test_flow_groups(void)
{
    finte_reset();
    g_grp_c1 = 0;
    g_grp_c2 = 0;
    g_grp_handle = finte_flow_group_create("grp-susp");
    g_grp_h1 = finte_flow_create("grp1", &p_grp1, 4096,
                                 FINTE_PERSONA_NATIVE);
    g_grp_h2 = finte_flow_create("grp2", &p_grp2, 4096,
                                 FINTE_PERSONA_NATIVE);
    fhandle_t ctrl = finte_flow_create("grp-sctrl", &p_grp_sctrl, 8192,
                                       FINTE_PERSONA_NATIVE);
    fflow_t *g1 = finte_flow_lookup(g_grp_h1);
    fflow_t *g2 = finte_flow_lookup(g_grp_h2);
    fflow_t *cf = finte_flow_lookup(ctrl);
    CHECK(g_grp_handle != FINTE_HANDLE_NONE && g_grp_h1 != FINTE_HANDLE_NONE &&
          g_grp_h2 != FINTE_HANDLE_NONE && ctrl != FINTE_HANDLE_NONE &&
          g1 && g2 && cf);
    if (!g1 || !g2 || !cf) {
        return;
    }
    CHECK(finte_flow_group_count(g_grp_handle) == 0);
    CHECK_ERR(finte_flow_group_add(FINTE_HANDLE_NONE, g_grp_h1),
              FINTE_ERR_NOENT);
    CHECK_ERR(finte_flow_group_suspend(FINTE_HANDLE_NONE), FINTE_ERR_NOENT);
    CHECK_OK(finte_flow_group_add(g_grp_handle, g_grp_h1));
    CHECK_OK(finte_flow_group_add(g_grp_handle, g_grp_h2));
    CHECK(finte_flow_group_count(g_grp_handle) == 2);
    CHECK_OK(finte_flow_group_add(g_grp_handle, g_grp_h1));
    CHECK(finte_flow_group_count(g_grp_handle) == 2);
    /* Membership is organization only: no capabilities are granted. */
    CHECK(finte_cap_table_count(g1) == 0 &&
          finte_cap_table_count(g2) == 0);

    CHECK_OK(finte_flow_start(g_grp_h1));
    CHECK_OK(finte_flow_start(g_grp_h2));
    CHECK_OK(finte_flow_start(ctrl));
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_grp_susp_status == FINTE_OK);
    CHECK(g_grp_susp_states == 1);
    CHECK(g_grp_frozen == 1);
    CHECK(g_grp_double_susp == FINTE_OK);
    CHECK(g_grp_resume_status == FINTE_OK);
    CHECK(g_grp_join1 == FINTE_OK && g_grp_join2 == FINTE_OK);
    CHECK(g_grp_final_states == 1);
    CHECK(g_grp_c1 == 20 && g_grp_c2 == 20);
    CHECK(finte_flow_group_count(g_grp_handle) == 2);
    CHECK_OK(finte_flow_group_terminate(g_grp_handle, 1));
    CHECK_OK(finte_flow_group_remove(g_grp_handle, g_grp_h1));
    CHECK_OK(finte_flow_group_remove(g_grp_handle, g_grp_h2));
    CHECK(finte_flow_group_count(g_grp_handle) == 0);
    finte_node_unref(g_grp_handle);

    /* Group termination is deterministic and idempotent for live members. */
    finte_reset();
    g_grp_c1 = 0;
    g_grp_c2 = 0;
    g_grp_handle = finte_flow_group_create("grp-term");
    g_grp_h1 = finte_flow_create("grp1", &p_grp1, 4096,
                                 FINTE_PERSONA_NATIVE);
    g_grp_h2 = finte_flow_create("grp2", &p_grp2, 4096,
                                 FINTE_PERSONA_NATIVE);
    ctrl = finte_flow_create("grp-tctrl", &p_grp_tctrl, 8192,
                             FINTE_PERSONA_NATIVE);
    g1 = finte_flow_lookup(g_grp_h1);
    g2 = finte_flow_lookup(g_grp_h2);
    cf = finte_flow_lookup(ctrl);
    CHECK(g1 && g2 && cf && g_grp_handle != FINTE_HANDLE_NONE);
    if (!g1 || !g2 || !cf) {
        return;
    }
    CHECK_OK(finte_flow_group_add(g_grp_handle, g_grp_h1));
    CHECK_OK(finte_flow_group_add(g_grp_handle, g_grp_h2));
    CHECK_OK(finte_flow_start(g_grp_h1));
    CHECK_OK(finte_flow_start(g_grp_h2));
    CHECK_OK(finte_flow_start(ctrl));
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    CHECK(g_grp_term_status == FINTE_OK);
    CHECK(g_grp_term_states == 1);
    CHECK(g_grp_term_frozen == 1);
    CHECK(g_grp_term_status2 == FINTE_OK);
    CHECK(g_grp_term_joins == 1);
    finte_node_unref(g_grp_handle);
}

static void test_persona(void)
{
    static const char hello[] = "compat-data";
    static const char path[] = "/hello.txt";
    /* T5.2 runtime boundary policy and architecture-specific capability
     * matrix; host is x86_64 so the x86 compatibility caps are present. */
    CHECK(finte_compat_persona_supported() == 1);
#if defined(FINTE_ARCH_X86_64)
    CHECK(finte_compat_linux_ring3_supported() == 1);
    CHECK(finte_compat_linux_aout_supported() == 1);
    CHECK(finte_compat_arch_caps() ==
          (FINTE_COMPAT_CAP_PERSONA | FINTE_COMPAT_CAP_LINUX_ELF |
           FINTE_COMPAT_CAP_AOUT32 | FINTE_COMPAT_CAP_LINUX_32BIT));
#else
    CHECK(finte_compat_linux_ring3_supported() == 0);
    CHECK(finte_compat_linux_aout_supported() == 0);
    CHECK(finte_compat_arch_caps() == FINTE_COMPAT_CAP_PERSONA);
#endif
    /* Native flows cannot enter the capability translator or bootstrap the
     * Linux persona; compatibility authority is opt-in by persona. */
    fflow_t *native_only = flow_with_handle("native-no-linux", NULL, 1024);
    CHECK(native_only != NULL);
    if (native_only) {
        CHECK(finte_linux_call(native_only, FINTE_NR_getpid, NULL) ==
              -FINTE_EINVAL);
        CHECK(finte_linux_bootstrap(native_only, 0, 0, 0).status ==
              FINTE_ERR_TYPE);
        CHECK(native_only->persona == FINTE_PERSONA_NATIVE);
    }
    fhandle_t console = finte_console_create("console");
    fhandle_t dir = finte_dir_create("/");
    fhandle_t file = finte_file_create("hello.txt", hello, sizeof(hello) - 1);
    fhandle_t arena = finte_arena_create("heap", 2 * 1024 * 1024);
    CHECK(console && dir && file && arena);
    CHECK_OK(finte_dir_add(dir, "hello.txt", file));

    fhandle_t fh = finte_flow_create("guest", &finte_linux_guest_program,
                                     8192, FINTE_PERSONA_LINUX);
    fflow_t *f = finte_flow_lookup(fh);
    CHECK(f != NULL);
    int cc = finte_cap_install(f, console, FINTE_R_WRITE | FINTE_R_READ);
    int dc = finte_cap_install(f, dir, FINTE_R_READ);
    int ac = finte_cap_install(f, arena, FINTE_R_WRITE);
    CHECK(cc == 0 && dc == 1 && ac == 2);
    CHECK_OK(finte_linux_bootstrap(f, (uint16_t)cc, (uint16_t)dc, (uint16_t)ac));

    uint64_t args[6] = { (uint64_t)(int64_t)FINTE_AT_FDCWD,
                         (uint64_t)(uintptr_t)path, FINTE_O_RDONLY, 0, 0, 0 };
    int64_t fd = finte_linux_call(f, FINTE_NR_openat, args);
    CHECK(fd == 3);

    char buf[32];
    finte_memset(buf, 0, sizeof(buf));
    uint64_t rargs[6] = { (uint64_t)fd, (uint64_t)(uintptr_t)buf, sizeof(buf) - 1,
                          0, 0, 0 };
    int64_t n = finte_linux_call(f, FINTE_NR_read, rargs);
    CHECK(n == (int64_t)(sizeof(hello) - 1));
    CHECK(finte_memcmp(buf, hello, sizeof(hello) - 1) == 0);

    flinux_stat_t st;
    finte_memset(&st, 0, sizeof(st));
    uint64_t sargs[6] = { (uint64_t)fd, (uint64_t)(uintptr_t)&st, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_fstat, sargs) == 0);
    CHECK(st.size == sizeof(hello) - 1);

    uint64_t wargs[6] = { (uint64_t)fd, (uint64_t)(uintptr_t)"x", 1, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_write, wargs) == -FINTE_EROFS);

    uint64_t margs[6] = { 0, 4096, FINTE_PROT_READ | FINTE_PROT_WRITE,
                          FINTE_MAP_PRIVATE | FINTE_MAP_ANONYMOUS,
                          (uint64_t)-1, 0 };
    int64_t addr = finte_linux_call(f, FINTE_NR_mmap, margs);
    CHECK(addr > 0);
    if (addr > 0) {
        char *mem = (char *)(uintptr_t)addr;
        finte_memcpy(mem, "xyz", 3);
        CHECK(mem[0] == 'x' && mem[1] == 'y' && mem[2] == 'z');
    }

    flinux_utsname_t un;
    finte_memset(&un, 0, sizeof(un));
    uint64_t uargs[6] = { (uint64_t)(uintptr_t)&un, 0, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_uname, uargs) == 0);
    CHECK(finte_strcmp(un.sysname, "Linux") == 0);
    CHECK(finte_strcmp(un.machine, "x86_64") == 0);

    CHECK(finte_linux_call(f, FINTE_NR_getpid, NULL) == (int64_t)f->slot + 1);
    uint8_t rnd[8];
    uint64_t gargs[6] = { (uint64_t)(uintptr_t)rnd, sizeof(rnd), 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_getrandom, gargs) == (int64_t)sizeof(rnd));

    uint64_t fargs[6] = { (uint64_t)(int64_t)FINTE_AT_FDCWD,
                          (uint64_t)(uintptr_t)path,
                          (uint64_t)(uintptr_t)&st, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_newfstatat, fargs) == 0);
    CHECK(st.size == sizeof(hello) - 1);

    CHECK(finte_linux_call(f, 9999, NULL) == -FINTE_ENOSYS);
    uint64_t cargs[6] = { (uint64_t)fd, 0, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_close, cargs) == 0);
    CHECK(finte_linux_call(f, FINTE_NR_read, rargs) == -FINTE_EBADF);

    /* open/stat/access */
    uint64_t oargs[6] = { (uint64_t)(uintptr_t)path, FINTE_O_RDONLY, 0, 0, 0, 0 };
    int64_t fd2 = finte_linux_call(f, FINTE_NR_open, oargs);
    CHECK(fd2 == 3);
    uint64_t stargs[6] = { (uint64_t)(uintptr_t)path,
                           (uint64_t)(uintptr_t)&st, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_stat, stargs) == 0);
    CHECK(st.size == sizeof(hello) - 1);
    uint64_t aargs[6] = { (uint64_t)(uintptr_t)path, FINTE_F_OK, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_access, aargs) == 0);
    aargs[1] = FINTE_W_OK;
    CHECK(finte_linux_call(f, FINTE_NR_access, aargs) == -FINTE_EROFS);

    /* getcwd */
    char cwd[8];
    finte_memset(cwd, 0, sizeof(cwd));
    uint64_t gwargs[6] = { (uint64_t)(uintptr_t)cwd, sizeof(cwd), 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_getcwd, gwargs) == 2);
    CHECK(cwd[0] == '/' && cwd[1] == '\0');

    /* dup/dup2 */
    uint64_t dargs[6] = { (uint64_t)fd2, 0, 0, 0, 0, 0 };
    int64_t fd3 = finte_linux_call(f, FINTE_NR_dup, dargs);
    CHECK(fd3 == 4);
    uint64_t d2args[6] = { (uint64_t)fd2, 7, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_dup2, d2args) == 7);
    CHECK(finte_linux_call(f, FINTE_NR_close,
                           (uint64_t[]){ (uint64_t)fd2, 0, 0, 0, 0, 0 }) == 0);
    char dbuf[16];
    finte_memset(dbuf, 0, sizeof(dbuf));
    uint64_t drargs[6] = { (uint64_t)fd3, (uint64_t)(uintptr_t)dbuf,
                           sizeof(dbuf) - 1, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_read, drargs) ==
          (int64_t)(sizeof(hello) - 1));
    CHECK(finte_memcmp(dbuf, hello, sizeof(hello) - 1) == 0);
    CHECK(finte_linux_call(f, FINTE_NR_close,
                           (uint64_t[]){ (uint64_t)fd3, 0, 0, 0, 0, 0 }) == 0);
    CHECK(finte_linux_call(f, FINTE_NR_close,
                           (uint64_t[]){ 7, 0, 0, 0, 0, 0 }) == 0);

    /* Small compatibility calls. */
    flinux_timespec_t res;
    finte_memset(&res, 0, sizeof(res));
    uint64_t resargs[6] = { FINTE_CLOCK_MONOTONIC,
                            (uint64_t)(uintptr_t)&res, 0, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_clock_getres, resargs) == 0);
    CHECK(res.tv_sec == 0 && res.tv_nsec == 1);

    uint64_t mask = 0;
    uint64_t affargs[6] = { 0, sizeof(mask), (uint64_t)(uintptr_t)&mask, 0, 0, 0 };
    CHECK(finte_linux_call(f, FINTE_NR_sched_getaffinity, affargs) == 8);
    CHECK((mask & 1u) != 0);
    CHECK(finte_linux_call(f, FINTE_NR_prlimit64, NULL) == 0);
    CHECK(finte_linux_call(f, FINTE_NR_sched_yield, NULL) == 0);
    CHECK(finte_linux_call(f, FINTE_NR_getppid, NULL) == 0);
    CHECK(finte_linux_call(f, FINTE_NR_readlink, NULL) == -FINTE_EINVAL);
}

static void test_no_ambient_authority(void)
{
    fflow_t *f = flow_with_handle("bare", NULL, 1024);
    CHECK(f != NULL);
    CHECK_ERR(fx_console_write(f, 0, "", 0), FINTE_ERR_NOENT);
    CHECK(finte_get_stats().caps_denied > 0);
}

static void test_demo(void)
{
    CHECK_OK(finte_demo_bootstrap());
    finte_run();
    CHECK(finte_run_status() == FINTE_OK);
    const fdemo_result_t *d = finte_demo_result();
    CHECK(d->ok == 1);
    CHECK(d->produced == 12);
    CHECK(d->transformed == 12);
    CHECK(d->consumed == 12);
    CHECK(d->checksum == 650);
    CHECK(d->denied == 2);
}

static void test_ansi(void)
{
    ansi_parser_t p;
    ansi_init(&p, 7);
    CHECK(p.style.fg == 7);
    CHECK(p.style.bg == 0);
    CHECK(p.style.bold == 0);

    CHECK(ansi_feed(&p, 'A') == 0);
    const char *bright_red = "\x1b[1;31m";
    while (*bright_red) {
        CHECK(ansi_feed(&p, (unsigned char)*bright_red++) == 1);
    }
    CHECK(p.state == 0);
    CHECK(p.style.bold == 1);
    CHECK(p.style.fg == 1);
    CHECK(ansi_fg_index(&p.style) == 9);
    CHECK(ansi_vga_color(9) == 12);
    CHECK(ansi_rgb(9) == 0xFF5555u);

    const char *green_bg = "\x1b[42m";
    while (*green_bg) {
        CHECK(ansi_feed(&p, (unsigned char)*green_bg++) == 1);
    }
    CHECK(p.style.bg == 2);

    const char *bright_cyan = "\x1b[96m";
    while (*bright_cyan) {
        (void)ansi_feed(&p, (unsigned char)*bright_cyan++);
    }
    CHECK(p.style.fg == 14);
    CHECK(ansi_vga_color(14) == 11);
    CHECK(ansi_rgb(14) == 0x55FFFFu);

    const char *reset_fg = "\x1b[39m\x1b[49m";
    while (*reset_fg) {
        (void)ansi_feed(&p, (unsigned char)*reset_fg++);
    }
    CHECK(p.style.fg == 7);
    CHECK(p.style.bg == 0);

    const char *no_bold = "\x1b[22m";
    while (*no_bold) {
        (void)ansi_feed(&p, (unsigned char)*no_bold++);
    }
    CHECK(p.style.bold == 0);

    const char *reset = "\x1b[0m";
    while (*reset) {
        (void)ansi_feed(&p, (unsigned char)*reset++);
    }
    CHECK(p.style.fg == 7);
    CHECK(p.style.bg == 0);
    CHECK(p.style.bold == 0);

    ansi_init(&p, 15);
    const char *white_reset = "\x1b[1;97m\x1b[0m";
    while (*white_reset) {
        (void)ansi_feed(&p, (unsigned char)*white_reset++);
    }
    CHECK(p.style.fg == 15);
    CHECK(ansi_rgb(ansi_fg_index(&p.style)) == 0xFFFFFFu);

    /* A non-SGR final byte is consumed without changing the style. */
    const char *clear_screen = "\x1b[2J";
    while (*clear_screen) {
        CHECK(ansi_feed(&p, (unsigned char)*clear_screen++) == 1);
    }
    CHECK(p.state == 0);
    CHECK(p.style.fg == 15);
}

static void test_status_text(void)
{
    CHECK(finte_strcmp(finte_strstatus(FINTE_OK), "ok") == 0);
    CHECK(finte_strcmp(finte_strstatus(FINTE_ERR_NOENT), "no-entry") == 0);
    CHECK(finte_strcmp(finte_strstatus(FINTE_ERR_EOF), "end-of-stream") == 0);
    CHECK(finte_strcmp(finte_strstatus(-99), "unknown") == 0);
    CHECK(finte_strcmp(finte_disk_error(0), "ok") == 0);
    CHECK(finte_strcmp(finte_disk_error(FINTE_ERR_NOENT), "not found") == 0);
    CHECK(finte_strcmp(finte_disk_error(FINTE_ERR_EOF), "end of file") == 0);
    CHECK(finte_strcmp(finte_disk_error(-99), "disk error") == 0);
}

static void test_pmm(void)
{
    (void)pmm_init(NULL, 0, 0);
    CHECK(pmm_active() == 0);

    fboot_mmap_entry_t map[1];
    map[0].base = 0x100000;
    map[0].length = 0x10000;
    map[0].type = FINTE_BOOT_MMAP_USABLE;
    map[0].flags = 0;
    fboot_info_t bi;
    finte_memset(&bi, 0, sizeof(bi));
    bi.flags = FINTE_BOOT_FLAG_MEMMAP;
    bi.memmap_addr = (uint64_t)(uintptr_t)map;
    bi.memmap_count = 1;
    bi.memmap_desc_size = sizeof(map[0]);

    CHECK(pmm_init(&bi, 0x100000, 0x110000) == 0);
    CHECK(pmm_active() == 1);
    CHECK(pmm_total_pages() == 16);
    CHECK(pmm_free_page_count() == 16);
    CHECK(pmm_reserve(0x100000, 0x1000) == 0);
    CHECK(pmm_free_page_count() == 15);
    uint64_t a = pmm_alloc_pages(1);
    CHECK(a == 0x101000);
    uint64_t b = pmm_alloc_pages(2);
    CHECK(b == 0x102000);
    CHECK(pmm_owns(a, 4096) == 1);
    CHECK(pmm_owns(b, 8192) == 1);
    CHECK(pmm_owns(0x200000, 4096) == 0);
    pmm_free_pages(b, 2);
    CHECK(pmm_free_page_count() == 14);
    pmm_free_pages(a, 1);
    CHECK(pmm_free_page_count() == 15);
    CHECK(pmm_init(NULL, 0, 0) != 0);
    CHECK(pmm_active() == 0);
}

static void test_pmm_churn(void)
{
    fboot_mmap_entry_t map[2];
    finte_memset(map, 0, sizeof(map));
    map[0].base = 0x100000;
    map[0].length = 0x8000; /* 8 pages */
    map[0].type = FINTE_BOOT_MMAP_USABLE;
    map[1].base = 0x10C000;
    map[1].length = 0x4000; /* 4 pages; 0x108000-0x10C000 stays reserved */
    map[1].type = FINTE_BOOT_MMAP_USABLE;

    fboot_info_t bi;
    finte_memset(&bi, 0, sizeof(bi));
    bi.flags = FINTE_BOOT_FLAG_MEMMAP;
    bi.memmap_addr = (uint64_t)(uintptr_t)map;
    bi.memmap_count = 2;
    bi.memmap_desc_size = sizeof(map[0]);

    CHECK(pmm_init(&bi, 0x100000, 0x110000) == 0);
    CHECK(pmm_free_page_count() == 12);

    uint64_t a = pmm_alloc_pages(4);
    CHECK(a == 0x100000);
    CHECK(pmm_free_page_count() == 8);
    CHECK(pmm_alloc_pages(9) == 0);
    uint64_t b = pmm_alloc_pages(4);
    CHECK(b == 0x104000);
    CHECK(pmm_free_page_count() == 4);
    uint64_t c = pmm_alloc_pages(1);
    CHECK(c == 0x10C000);
    CHECK(pmm_free_page_count() == 3);

    pmm_free_pages(c, 1);
    CHECK(pmm_free_page_count() == 4);
    pmm_free_pages(c, 1);
    CHECK(pmm_free_page_count() == 4);

    pmm_free_pages(b, 4);
    CHECK(pmm_free_page_count() == 8);
    CHECK(pmm_reserve(a, 4 * 4096) == 0);
    pmm_free_pages(a, 4);
    CHECK(pmm_free_page_count() == 8);

    uint64_t got[16];
    uint32_t n = 0;
    while (n < 16 && (got[n] = pmm_alloc_pages(1)) != 0) {
        n++;
    }
    CHECK(n == 8);
    CHECK(pmm_free_page_count() == 0);
    CHECK(pmm_alloc_pages(1) == 0);
    for (uint32_t i = 0; i < n; i++) {
        pmm_free_pages(got[i], 1);
    }
    CHECK(pmm_free_page_count() == 8);
    CHECK(pmm_alloc_pages(0) == 0);
    CHECK(pmm_alloc_pages(pmm_total_pages() + 1) == 0);
    CHECK(pmm_init(NULL, 0, 0) != 0);
    CHECK(pmm_active() == 0);
}

static void test_process_space(void)
{
    CHECK(finte_as_live_spaces() == 0);
    faddr_space_t *as = finte_as_create();
    CHECK(as != NULL);
    void *rx = finte_as_alloc_page(as);
    void *rw = finte_as_alloc_page(as);
    CHECK(rx != NULL);
    CHECK(rw != NULL);
    CHECK(finte_as_map(as, FPROC_USER_BASE, (uint64_t)(uintptr_t)rx,
                       FPROC_PROT_READ | FPROC_PROT_EXEC) == 0);
    CHECK(finte_as_map(as, FPROC_USER_BASE + 4096u,
                       (uint64_t)(uintptr_t)rw,
                       FPROC_PROT_READ | FPROC_PROT_WRITE) == 0);
    void *rwx = finte_as_alloc_page(as);
    CHECK(rwx != NULL);
    CHECK(finte_as_map(as, FPROC_USER_BASE + 8192u,
                       (uint64_t)(uintptr_t)rwx,
                       FPROC_PROT_READ | FPROC_PROT_WRITE |
                           FPROC_PROT_EXEC) == FINTE_ERR_PERM);
#if defined(FINTE_ARCH_X86_64)
    /* Historical a.out RWX is confined to an explicit compatibility address
     * space opt-in; clearing the flag restores W^X for native spaces. */
    as->allow_rwx = 1;
    CHECK(finte_as_map(as, FPROC_USER_BASE + 8192u,
                       (uint64_t)(uintptr_t)rwx,
                       FPROC_PROT_READ | FPROC_PROT_WRITE |
                           FPROC_PROT_EXEC) == 0);
    as->allow_rwx = 0;
    uint64_t rwx_unmap = 0;
    CHECK(finte_as_unmap(as, FPROC_USER_BASE + 8192u, &rwx_unmap) == 0);
    CHECK(rwx_unmap == (uint64_t)(uintptr_t)rwx);
    CHECK(finte_as_map(as, FPROC_USER_BASE + 8192u,
                       (uint64_t)(uintptr_t)rwx,
                       FPROC_PROT_READ | FPROC_PROT_WRITE |
                           FPROC_PROT_EXEC) == FINTE_ERR_PERM);
#endif
    finte_as_free_page(as, rwx);
    uint32_t rxp = finte_as_prot(as, FPROC_USER_BASE);
    uint32_t rwp = finte_as_prot(as, FPROC_USER_BASE + 4096u);
    CHECK((rxp & FPROC_PROT_EXEC) != 0);
    CHECK((rxp & FPROC_PROT_WRITE) == 0);
    CHECK(finte_as_translate(as, FPROC_USER_BASE, 1) == 0);
    CHECK(finte_as_translate(as, FPROC_USER_BASE, 0) != 0);
    CHECK((rwp & FPROC_PROT_WRITE) != 0);
    CHECK((rwp & FPROC_PROT_EXEC) == 0);
    CHECK(finte_as_translate(as, FPROC_USER_BASE + 4096u, 1) != 0);
    *(uint64_t *)(uintptr_t)rw = 0x1122334455667788ull;

    faddr_space_t *clone = finte_as_clone(as);
    CHECK(clone != NULL);
    CHECK(finte_as_prot(clone, FPROC_USER_BASE) == rxp);
    uint64_t rw_pa = finte_as_translate(as, FPROC_USER_BASE + 4096u, 0);
    CHECK(rw_pa == (uint64_t)(uintptr_t)rw);
    CHECK(finte_as_translate(clone, FPROC_USER_BASE + 4096u, 0) == rw_pa);
    /* Both mappings are read-only and share the same physical page. */
    CHECK(finte_as_translate(as, FPROC_USER_BASE + 4096u, 1) == 0);
    CHECK(finte_as_translate(clone, FPROC_USER_BASE + 4096u, 1) == 0);
    CHECK(*(uint64_t *)(uintptr_t)rw_pa == 0x1122334455667788ull);
    /* The clone's write fault makes a private copy. */
    CHECK(finte_as_cow_fault(clone, FPROC_USER_BASE + 4096u, 1) == 0);
    uint64_t cow_pa = finte_as_translate(clone, FPROC_USER_BASE + 4096u, 0);
    CHECK(cow_pa != 0 && cow_pa != rw_pa);
    CHECK(finte_as_translate(clone, FPROC_USER_BASE + 4096u, 1) != 0);
    CHECK(*(uint64_t *)(uintptr_t)cow_pa == 0x1122334455667788ull);
    *(uint64_t *)(uintptr_t)cow_pa = 0xDEADBEEFCAFEF00Dull;
    CHECK(*(uint64_t *)(uintptr_t)rw_pa == 0x1122334455667788ull);
    /* The parent is the last owner, so its fault upgrades in place. */
    CHECK(finte_as_cow_fault(as, FPROC_USER_BASE + 4096u, 1) == 0);
    CHECK(finte_as_translate(as, FPROC_USER_BASE + 4096u, 0) == rw_pa);
    CHECK(finte_as_translate(as, FPROC_USER_BASE + 4096u, 1) != 0);
    CHECK(*(uint64_t *)(uintptr_t)rw_pa == 0x1122334455667788ull);
    CHECK(finte_as_live_spaces() == 2);
    finte_as_unref(clone);
    CHECK(finte_as_live_spaces() == 1);

    uint64_t unmap_pa = 0;
    CHECK(finte_as_unmap(as, FPROC_USER_BASE, &unmap_pa) == 0);
    CHECK(unmap_pa == (uint64_t)(uintptr_t)rx);
    CHECK(finte_as_translate(as, FPROC_USER_BASE, 0) == 0);
    finte_as_unref(as);
    CHECK(finte_as_live_spaces() == 0);
}

static void fdt_w32(uint8_t *b, size_t *p, uint32_t v)
{
    b[(*p)++] = (uint8_t)(v >> 24);
    b[(*p)++] = (uint8_t)(v >> 16);
    b[(*p)++] = (uint8_t)(v >> 8);
    b[(*p)++] = (uint8_t)v;
}

static void fdt_aligned(size_t *p)
{
    *p = (*p + 3u) & ~3u;
}

static uint32_t fdt_add_string(uint8_t *strs, size_t *slen, const char *s)
{
    uint32_t off = (uint32_t)*slen;
    size_t n = finte_strlen(s) + 1u;
    finte_memcpy(strs + *slen, s, n);
    *slen += n;
    return off;
}

static void fdt_node(uint8_t *b, size_t *p, const char *name)
{
    fdt_w32(b, p, 1);
    size_t n = finte_strlen(name) + 1u;
    finte_memcpy(b + *p, name, n);
    *p += n;
    fdt_aligned(p);
}

static void fdt_end_node(uint8_t *b, size_t *p)
{
    fdt_w32(b, p, 2);
}

static void fdt_prop(uint8_t *b, size_t *p, uint32_t nameoff,
                     const void *data, uint32_t len)
{
    fdt_w32(b, p, 3);
    fdt_w32(b, p, len);
    fdt_w32(b, p, nameoff);
    if (len) {
        finte_memcpy(b + *p, data, len);
    }
    *p += len;
    fdt_aligned(p);
}

static void fdt_be64(uint8_t *out, uint64_t v)
{
    for (int i = 7; i >= 0; i--) {
        out[7 - i] = (uint8_t)(v >> (i * 8));
    }
}

static void acpi_fix_checksum(uint8_t *p, size_t len, size_t off)
{
    p[off] = 0;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    p[off] = (uint8_t)(0u - sum);
}

static void test_platform_discovery(void)
{
    /* Synthetic FDT: PL011, GICv3 (2 reg entries), SMMUv3, memory, timer,
     * PSCI (SMC), virtio-mmio and 4 CPUs. Property reg appears before
     * compatible to exercise node finalization. */
    uint8_t fdt[2048];
    uint8_t strs[256];
    finte_memset(fdt, 0, sizeof(fdt));
    finte_memset(strs, 0, sizeof(strs));
    size_t slen = 0;
    uint32_t n_model = fdt_add_string(strs, &slen, "model");
    uint32_t n_compat = fdt_add_string(strs, &slen, "compatible");
    uint32_t n_reg = fdt_add_string(strs, &slen, "reg");
    uint32_t n_ac = fdt_add_string(strs, &slen, "#address-cells");
    uint32_t n_sc = fdt_add_string(strs, &slen, "#size-cells");
    uint32_t n_dt = fdt_add_string(strs, &slen, "device_type");
    uint32_t n_intr = fdt_add_string(strs, &slen, "interrupts");
    uint32_t n_method = fdt_add_string(strs, &slen, "method");
    uint32_t n_cpu_on = fdt_add_string(strs, &slen, "cpu_on");
    uint32_t n_sys_off = fdt_add_string(strs, &slen, "system_off");
    uint32_t n_phandle = fdt_add_string(strs, &slen, "phandle");
    uint32_t n_ranges = fdt_add_string(strs, &slen, "ranges");
    uint32_t n_iommu_map = fdt_add_string(strs, &slen, "iommu-map");
    size_t p = 56;
    fdt_node(fdt, &p, "");
    const char model[] = "test,board";
    fdt_prop(fdt, &p, n_model, model, sizeof(model));
    const char compat[] = "test,board";
    fdt_prop(fdt, &p, n_compat, compat, sizeof(compat));
    uint8_t cells2[4] = { 0, 0, 0, 2 };
    fdt_prop(fdt, &p, n_ac, cells2, 4);
    fdt_prop(fdt, &p, n_sc, cells2, 4);
    fdt_node(fdt, &p, "memory@40000000");
    uint8_t reg_mem[16];
    fdt_be64(reg_mem, 0x40000000ull);
    fdt_be64(reg_mem + 8, 0x20000000ull);
    fdt_prop(fdt, &p, n_reg, reg_mem, 16);
    const char dtmem[] = "memory";
    fdt_prop(fdt, &p, n_dt, dtmem, sizeof(dtmem));
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "pl011@9000000");
    uint8_t reg_uart[16];
    fdt_be64(reg_uart, 0x09000000ull);
    fdt_be64(reg_uart + 8, 0x1000ull);
    fdt_prop(fdt, &p, n_reg, reg_uart, 16);
    const char c_pl011[] = "arm,pl011\0arm,primecell";
    fdt_prop(fdt, &p, n_compat, c_pl011, sizeof(c_pl011));
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "intc@8000000");
    uint8_t reg_gic[32];
    fdt_be64(reg_gic, 0x08000000ull);
    fdt_be64(reg_gic + 8, 0x10000ull);
    fdt_be64(reg_gic + 16, 0x080A0000ull);
    fdt_be64(reg_gic + 24, 0x80000ull);
    fdt_prop(fdt, &p, n_reg, reg_gic, 32);
    const char c_gic3[] = "arm,gic-v3";
    fdt_prop(fdt, &p, n_compat, c_gic3, sizeof(c_gic3));
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "smmu@8080000");
    uint8_t reg_smmu[16];
    fdt_be64(reg_smmu, 0x08080000ull);
    fdt_be64(reg_smmu + 8, 0x20000ull);
    fdt_prop(fdt, &p, n_reg, reg_smmu, 16);
    uint8_t smmu_intr[48];
    size_t sip = 0;
    for (int k = 0; k < 4; k++) {
        fdt_w32(smmu_intr, &sip, 0);
        fdt_w32(smmu_intr, &sip, (uint32_t)(0x4a + k));
        fdt_w32(smmu_intr, &sip, 1);
    }
    fdt_prop(fdt, &p, n_intr, smmu_intr, 48);
    const char c_smmu[] = "arm,smmu-v3";
    fdt_prop(fdt, &p, n_compat, c_smmu, sizeof(c_smmu));
    uint8_t phandle_buf[4];
    size_t php = 0;
    fdt_w32(phandle_buf, &php, 0x55u);
    fdt_prop(fdt, &p, n_phandle, phandle_buf, 4);
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "smmu@80c0000");
    uint8_t reg_smmu2[16];
    fdt_be64(reg_smmu2, 0x080C0000ull);
    fdt_be64(reg_smmu2 + 8, 0x20000ull);
    fdt_prop(fdt, &p, n_reg, reg_smmu2, 16);
    uint8_t smmu_intr2[12];
    size_t sip2 = 0;
    fdt_w32(smmu_intr2, &sip2, 0); fdt_w32(smmu_intr2, &sip2, 0x4b);
    fdt_w32(smmu_intr2, &sip2, 1);
    fdt_prop(fdt, &p, n_intr, smmu_intr2, 12);
    fdt_prop(fdt, &p, n_compat, c_smmu, sizeof(c_smmu));
    size_t php2 = 0;
    fdt_w32(phandle_buf, &php2, 0x56u);
    fdt_prop(fdt, &p, n_phandle, phandle_buf, 4);
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "pcie@10000000");
    uint8_t reg_pcie[16];
    fdt_be64(reg_pcie, 0x3f000000ull);
    fdt_be64(reg_pcie + 8, 0x1000000ull);
    fdt_prop(fdt, &p, n_reg, reg_pcie, 16);
    uint8_t ranges_pcie[28];
    size_t rp = 0;
    fdt_w32(ranges_pcie, &rp, 0x02000000u);
    fdt_w32(ranges_pcie, &rp, 0x00000000u);
    fdt_w32(ranges_pcie, &rp, 0x10000000u);
    fdt_w32(ranges_pcie, &rp, 0x00000000u);
    fdt_w32(ranges_pcie, &rp, 0x10000000u);
    fdt_w32(ranges_pcie, &rp, 0x00000000u);
    fdt_w32(ranges_pcie, &rp, 0x2eff0000u);
    fdt_prop(fdt, &p, n_ranges, ranges_pcie, 28);
    uint8_t iommu_map[48];
    size_t mp = 0;
    fdt_w32(iommu_map, &mp, 0x00000000u);
    fdt_w32(iommu_map, &mp, 0x00000055u);
    fdt_w32(iommu_map, &mp, 0x00000000u);
    fdt_w32(iommu_map, &mp, 0x00000008u);
    fdt_w32(iommu_map, &mp, 0x00000010u);
    fdt_w32(iommu_map, &mp, 0x00000056u);
    fdt_w32(iommu_map, &mp, 0x00000100u);
    fdt_w32(iommu_map, &mp, 0x00000010u);
    /* Unknown phandle: must be dropped rather than matched to an SMMU. */
    fdt_w32(iommu_map, &mp, 0x00000100u);
    fdt_w32(iommu_map, &mp, 0x00000099u);
    fdt_w32(iommu_map, &mp, 0x00000200u);
    fdt_w32(iommu_map, &mp, 0x00000010u);
    fdt_prop(fdt, &p, n_iommu_map, iommu_map, 48);
    const char c_pcie[] = "pci-host-ecam-generic";
    fdt_prop(fdt, &p, n_compat, c_pcie, sizeof(c_pcie));
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "timer");
    uint8_t intr[48];
    size_t ip = 0;
    fdt_w32(intr, &ip, 1); fdt_w32(intr, &ip, 13); fdt_w32(intr, &ip, 4);
    fdt_w32(intr, &ip, 1); fdt_w32(intr, &ip, 14); fdt_w32(intr, &ip, 4);
    fdt_w32(intr, &ip, 1); fdt_w32(intr, &ip, 11); fdt_w32(intr, &ip, 4);
    fdt_w32(intr, &ip, 1); fdt_w32(intr, &ip, 10); fdt_w32(intr, &ip, 4);
    fdt_prop(fdt, &p, n_intr, intr, sizeof(intr));
    const char c_timer[] = "arm,armv8-timer";
    fdt_prop(fdt, &p, n_compat, c_timer, sizeof(c_timer));
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "psci");
    const char m_smc[] = "smc";
    fdt_prop(fdt, &p, n_method, m_smc, sizeof(m_smc));
    uint8_t psci_cpu_on[4];
    size_t pp = 0;
    fdt_w32(psci_cpu_on, &pp, 0x84000003u);
    fdt_prop(fdt, &p, n_cpu_on, psci_cpu_on, 4);
    uint8_t psci_sys_off[4];
    pp = 0;
    fdt_w32(psci_sys_off, &pp, 0x8400000Fu);
    fdt_prop(fdt, &p, n_sys_off, psci_sys_off, 4);
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "virtio_mmio@a000000");
    uint8_t reg_virtio[16];
    fdt_be64(reg_virtio, 0x0A000000ull);
    fdt_be64(reg_virtio + 8, 0x200ull);
    fdt_prop(fdt, &p, n_reg, reg_virtio, 16);
    const char c_virtio[] = "virtio,mmio";
    fdt_prop(fdt, &p, n_compat, c_virtio, sizeof(c_virtio));
    fdt_end_node(fdt, &p);
    fdt_node(fdt, &p, "cpus");
    uint8_t cells1[4] = { 0, 0, 0, 1 };
    uint8_t cells0[4] = { 0, 0, 0, 0 };
    fdt_prop(fdt, &p, n_ac, cells1, 4);
    fdt_prop(fdt, &p, n_sc, cells0, 4);
    for (int i = 0; i < 4; i++) {
        char cname[8] = { 'c', 'p', 'u', '@', (char)('0' + i), 0 };
        fdt_node(fdt, &p, cname);
        uint8_t regv[4] = { 0, 0, 0, (uint8_t)i };
        fdt_prop(fdt, &p, n_reg, regv, 4);
        fdt_end_node(fdt, &p);
    }
    fdt_end_node(fdt, &p);
    fdt_end_node(fdt, &p);
    fdt_w32(fdt, &p, 9); /* FDT_END */
    size_t struct_len = p - 56;
    size_t strings_off = p;
    finte_memcpy(fdt + strings_off, strs, slen);
    size_t totalsize = strings_off + slen;
    fdt[0] = 0xD0; fdt[1] = 0x0D; fdt[2] = 0xFE; fdt[3] = 0xED;
    uint32_t hdr[10] = {
        0xD00DFEEDu, (uint32_t)totalsize, 56, (uint32_t)strings_off, 40, 17, 16,
        0, (uint32_t)slen, (uint32_t)struct_len
    };
    for (int i = 0; i < 10; i++) {
        fdt[i * 4 + 0] = (uint8_t)(hdr[i] >> 24);
        fdt[i * 4 + 1] = (uint8_t)(hdr[i] >> 16);
        fdt[i * 4 + 2] = (uint8_t)(hdr[i] >> 8);
        fdt[i * 4 + 3] = (uint8_t)hdr[i];
    }
    /* DTB header magic is stored big-endian; bytes 0..3 must be D0 0D FE ED. */
    fdt[0] = 0xD0; fdt[1] = 0x0D; fdt[2] = 0xFE; fdt[3] = 0xED;

    fplatform_info_t pi;
    finte_platform_defaults_arm64(&pi);
    pi.timer_irq = 99;
    CHECK(finte_platform_parse_fdt(fdt, totalsize, &pi) == 0);
    CHECK(pi.gic_version == 3);
    CHECK(pi.gicd_base == 0x08000000ull && pi.gicr_base == 0x080A0000ull);
    CHECK(pi.uart_base == 0x09000000ull);
    CHECK(pi.ram_base == 0x40000000ull && pi.ram_size == 0x20000000ull);
    CHECK(pi.cpu_count == 4);
    CHECK(pi.timer_irq == 30);
    CHECK(pi.psci_method == FPLATFORM_PSCI_SMC &&
          pi.psci_cpu_on == 0x84000003ull &&
          pi.psci_system_off == 0x8400000Full);
    CHECK(pi.virtio_mmio_count == 1 &&
          pi.virtio_mmio[0].base == 0x0A000000ull &&
          pi.virtio_mmio[0].size == 0x200ull);
    CHECK(pi.smmu_count == 2 &&
          pi.smmus[0].base == 0x08080000ull &&
          pi.smmus[0].size == 0x20000ull &&
          (pi.smmus[0].discovery & FPLATFORM_SMMU_DTB) != 0 &&
          pi.smmus[0].event_irq == 0x4a + 32u &&
          pi.smmus[0].pri_irq == 0x4b + 32u &&
          pi.smmus[0].sync_irq == 0x4c + 32u &&
          pi.smmus[0].gerr_irq == 0x4d + 32u &&
          pi.smmus[1].base == 0x080C0000ull &&
          pi.smmus[1].event_irq == 0x4b + 32u &&
          pi.smmus[1].pri_irq == 0 && pi.smmus[1].sync_irq == 0 &&
          pi.smmus[1].gerr_irq == 0);
    CHECK(pi.pcie_ecam_base == 0x3f000000ull &&
          pi.pcie_ecam_size == 0x1000000ull);
    CHECK(pi.pcie_mmio_base == 0x10000000ull &&
          pi.pcie_mmio_size == 0x2eff0000ull);
    CHECK(pi.pcie_iommu_map_count == 2 &&
          pi.pcie_iommu_maps[0].input_base == 0 &&
          pi.pcie_iommu_maps[0].output_base == 0 &&
          pi.pcie_iommu_maps[0].length == 8u &&
          pi.pcie_iommu_maps[0].smmu_index == 0 &&
          pi.pcie_iommu_maps[1].input_base == 0x10u &&
          pi.pcie_iommu_maps[1].output_base == 0x100u &&
          pi.pcie_iommu_maps[1].length == 0x10u &&
          pi.pcie_iommu_maps[1].smmu_index == 1);
    CHECK(finte_platform_smmu_stream_split(8) == 8 &&
          finte_platform_smmu_stream_l1_entries(8) == 1u &&
          finte_platform_smmu_stream_split(16) == 8 &&
          finte_platform_smmu_stream_l1_entries(16) == 256u &&
          finte_platform_smmu_stream_l1_entries(20) == 4096u &&
          finte_platform_smmu_stream_split(7) == 0 &&
          finte_platform_smmu_stream_l1_entries(21) == 0);
    CHECK(finte_strcmp(pi.model, "test,board") == 0);
    CHECK(finte_platform_parse_fdt(fdt, totalsize - 8u, &pi) < 0);
    /* Failed parses leave the committed snapshot untouched. */
    CHECK(pi.gic_version == 3 && pi.virtio_mmio_count == 1 &&
          pi.timer_irq == 30);
    CHECK(finte_platform_parse_fdt(fdt, 39u, &pi) < 0);
    CHECK(finte_platform_parse_fdt(NULL, totalsize, &pi) < 0);

    /* Synthetic ACPI: RSDP -> XSDT -> MADT(GICD v3, GICR, 2 GICC) + SPCR + IORT. */
    uint8_t madt[256];
    finte_memset(madt, 0, sizeof(madt));
    finte_memcpy(madt, "APIC", 4);
    size_t mlen = 44 + 80 + 80 + 24 + 16;
    madt[4] = (uint8_t)mlen; madt[5] = (uint8_t)(mlen >> 8);
    madt[8] = 5;
    for (int c = 0; c < 2; c++) {
        size_t o = 44 + (size_t)c * 80u;
        madt[o] = 11;
        madt[o + 1] = 80;
        madt[o + 4] = (uint8_t)c;
        madt[o + 8] = (uint8_t)c;
        madt[o + 12] = 1; /* enabled */
        madt[o + 32] = 0x00; madt[o + 33] = 0x00;
        madt[o + 34] = 0x01; madt[o + 35] = 0x08; /* GICC 0x08010000 */
    }
    size_t gd = 44 + 160;
    madt[gd] = 12; madt[gd + 1] = 24;
    madt[gd + 8] = 0x00; madt[gd + 9] = 0x00; madt[gd + 10] = 0x00;
    madt[gd + 11] = 0x08; madt[gd + 12] = 0x00; madt[gd + 13] = 0x00;
    madt[gd + 14] = 0x00; madt[gd + 15] = 0x00; /* GICD 0x08000000 */
    madt[gd + 20] = 3;
    size_t gr = gd + 24;
    madt[gr] = 14; madt[gr + 1] = 16;
    madt[gr + 4] = 0x00; madt[gr + 5] = 0x00; madt[gr + 6] = 0x0A;
    madt[gr + 7] = 0x08; madt[gr + 8] = 0x00; madt[gr + 9] = 0x00;
    madt[gr + 10] = 0x00; madt[gr + 11] = 0x00; /* GICR 0x080A0000 */
    madt[gr + 12] = 0x00; madt[gr + 13] = 0x00; madt[gr + 14] = 0x08;
    madt[gr + 15] = 0x00; /* size 0x80000 */
    madt[4] = (uint8_t)mlen; madt[5] = (uint8_t)(mlen >> 8);
    madt[9] = 0;
    acpi_fix_checksum(madt, mlen, 9);
    uint8_t spcr[52];
    finte_memset(spcr, 0, sizeof(spcr));
    finte_memcpy(spcr, "SPCR", 4);
    spcr[4] = 52; spcr[8] = 2;
    spcr[36] = 3; /* ARM PL011 */
    spcr[40] = 0; /* memory space */
    spcr[44] = 0x00; spcr[45] = 0x00; spcr[46] = 0x00; spcr[47] = 0x09;
    spcr[48] = 0; spcr[49] = 0; spcr[50] = 0; spcr[51] = 0;
    acpi_fix_checksum(spcr, sizeof(spcr), 9);
    /* MCFG: segment 0 ECAM at 0x3f000000 covering buses 0..15 (16 MiB). */
    uint8_t mcfg[60];
    finte_memset(mcfg, 0, sizeof(mcfg));
    finte_memcpy(mcfg, "MCFG", 4);
    mcfg[4] = 60; mcfg[8] = 1;
    mcfg[44] = 0x00; mcfg[45] = 0x00; mcfg[46] = 0x00; mcfg[47] = 0x3f;
    mcfg[48] = 0x00; mcfg[49] = 0x00; mcfg[50] = 0x00; mcfg[51] = 0x00;
    mcfg[52] = 0; mcfg[53] = 0; /* segment 0 */
    mcfg[54] = 0; mcfg[55] = 15; /* start/end bus */
    acpi_fix_checksum(mcfg, sizeof(mcfg), 9);
    /* DSDT with Device(PCI0) -> Name(_CRS, ResourceTemplate(){ DWordMemory
     * MMIO window, QWordMemory ECAM window }) to exercise the bounded AML
     * resource scan for the PCIe MMIO window and ECAM fallback. */
    uint8_t res[73];
    finte_memset(res, 0, sizeof(res));
    res[0] = 0x87; res[1] = 23; res[2] = 0; /* DWord Address Space */
    res[4] = 0x0C; res[5] = 0x03;
    res[13] = 0x10; /* min 0x10000000 */
    res[14] = 0xFF; res[15] = 0xFF; res[16] = 0xEF; res[17] = 0x3E;
    res[22] = 0x00; res[23] = 0x00; res[24] = 0xFF; res[25] = 0x2E;
    uint8_t *q = res + 26;
    q[0] = 0x8A; q[1] = 43; q[2] = 0; /* QWord Address Space */
    q[4] = 0x0C; q[5] = 0x03;
    q[17] = 0x3F; /* min 0x3f000000 */
    q[22] = 0xFF; q[23] = 0xFF; q[24] = 0xFF; q[25] = 0x3F;
    q[38] = 0x00; q[39] = 0x00; q[40] = 0x00; q[41] = 0x01;
    res[72] = 0x79; /* EndTag */
    uint8_t dsdt[160];
    finte_memset(dsdt, 0, sizeof(dsdt));
    finte_memcpy(dsdt, "DSDT", 4);
    uint32_t dlen = 36u + 2u + 2u + 4u + 5u + 1u + 2u + 2u + sizeof(res);
    dsdt[4] = (uint8_t)dlen; dsdt[5] = (uint8_t)(dlen >> 8);
    dsdt[8] = 2;
    uint8_t *aml = dsdt + 36;
    size_t ao = 0;
    /* Device package length 89 = 2 length bytes + name(4) + NameOp(5) +
     * BufferOp(1 + 2 length bytes + 2 size bytes + 73 resource bytes). */
    aml[ao++] = 0x5B; aml[ao++] = 0x82;
    aml[ao++] = 0x49; aml[ao++] = 0x05;
    finte_memcpy(aml + ao, "PCI0", 4); ao += 4;
    aml[ao++] = 0x08;
    finte_memcpy(aml + ao, "_CRS", 4); ao += 4;
    /* Buffer package length 77 = 2 length bytes + 2 size bytes + 73 data. */
    aml[ao++] = 0x11; aml[ao++] = 0x4D; aml[ao++] = 0x04;
    aml[ao++] = 0x0A; aml[ao++] = (uint8_t)sizeof(res);
    finte_memcpy(aml + ao, res, sizeof(res)); ao += sizeof(res);
    CHECK(ao == dlen - 36u);
    acpi_fix_checksum(dsdt, dlen, 9);
    /* FADT pointing at the DSDT through X_DSDT. */
    uint8_t fadt[148];
    finte_memset(fadt, 0, sizeof(fadt));
    finte_memcpy(fadt, "FACP", 4);
    fadt[4] = 148; fadt[8] = 5;
    uint64_t daddr = (uint64_t)(uintptr_t)dsdt;
    for (int j = 0; j < 4; j++) {
        fadt[40 + j] = (uint8_t)(daddr >> (j * 8));
    }
    for (int j = 0; j < 8; j++) {
        fadt[140 + j] = (uint8_t)(daddr >> (j * 8));
    }
    acpi_fix_checksum(fadt, sizeof(fadt), 9);
    uint8_t iort[320];
    finte_memset(iort, 0, sizeof(iort));
    finte_memcpy(iort, "IORT", 4);
    uint32_t ilen = 48u + 68u + 68u + 116u;
    iort[4] = (uint8_t)ilen; iort[5] = (uint8_t)(ilen >> 8);
    iort[8] = 1;
    iort[36] = 3;             /* two SMMUv3 + root-complex nodes */
    iort[40] = 48;            /* node array offset */
    /* SMMUv3 node 0 (type 4, 68 bytes) at offset 48, base at node+16. */
    iort[48] = 4;
    iort[49] = 68; iort[50] = 0;
    iort[51] = 4;
    iort[64] = 0x00; iort[65] = 0x00; iort[66] = 0x05; iort[67] = 0x09;
    iort[68] = 0x00; iort[69] = 0x00; iort[70] = 0x00; iort[71] = 0x00;
    iort[48 + 44] = 106;      /* event GSIV 106 */
    iort[48 + 48] = 107;      /* PRI GSIV 107 */
    iort[48 + 52] = 109;      /* GERROR GSIV 109 */
    iort[48 + 56] = 108;      /* CMD_SYNC GSIV 108 */
    /* SMMUv3 node 1 at offset 116, base 0x09060000, event GSIV 110. */
    size_t smmu1 = 48 + 68;
    iort[smmu1] = 4;
    iort[smmu1 + 1] = 68; iort[smmu1 + 2] = 0;
    iort[smmu1 + 3] = 4;
    iort[smmu1 + 16] = 0x00; iort[smmu1 + 17] = 0x00;
    iort[smmu1 + 18] = 0x06; iort[smmu1 + 19] = 0x09;
    iort[smmu1 + 20] = 0x00; iort[smmu1 + 21] = 0x00;
    iort[smmu1 + 22] = 0x00; iort[smmu1 + 23] = 0x00;
    iort[smmu1 + 44] = 110;
    /* Root-complex node (type 2, 116 bytes) at offset 184 with two valid
     * ID mappings plus a skipped id_minus1=0xffffffff mapping and a mapping
     * with an unknown output reference that must be dropped. */
    size_t rc = smmu1 + 68;
    iort[rc] = 2;
    iort[rc + 1] = 116; iort[rc + 2] = 0;
    iort[rc + 3] = 2;
    iort[rc + 8] = 4;         /* mapping count */
    iort[rc + 12] = 36;       /* mapping offset */
    uint8_t *iomap = iort + rc + 36;
    iomap[4] = 0xFF; iomap[5] = 0x7F; /* input count - 1 = 0x7FFF */
    iomap[12] = 48;           /* output reference: SMMU0 */
    uint8_t *iomap1 = iomap + 20;
    iomap1[1] = 0x80;         /* input base 0x8000 */
    iomap1[4] = 0xFF; iomap1[5] = 0x7F;
    iomap1[9] = 0x80;         /* output base 0x8000 */
    iomap1[12] = (uint8_t)smmu1; /* output reference: SMMU1 */
    uint8_t *iomap2 = iomap1 + 20;
    iomap2[1] = 0x02;         /* input base 0x200 */
    iomap2[4] = 0xFF; iomap2[5] = 0xFF;
    iomap2[6] = 0xFF; iomap2[7] = 0xFF; /* id_minus1 = 0xffffffff: skip */
    iomap2[12] = 48;
    uint8_t *iomap3 = iomap2 + 20;
    iomap3[1] = 0x03;         /* input base 0x300 */
    iomap3[4] = 0x0F;         /* length 16 */
    iomap3[12] = 0x80;        /* unknown output reference: drop */
    acpi_fix_checksum(iort, ilen, 9);
    uint8_t xsdt[96];
    finte_memset(xsdt, 0, sizeof(xsdt));
    finte_memcpy(xsdt, "XSDT", 4);
    uint32_t xlen = 36 + 5 * 8;
    xsdt[4] = (uint8_t)xlen; xsdt[8] = 1;
    uintptr_t tbls[5] = { (uintptr_t)madt, (uintptr_t)spcr,
                          (uintptr_t)mcfg, (uintptr_t)fadt,
                          (uintptr_t)iort };
    for (int i = 0; i < 5; i++) {
        uint64_t v = (uint64_t)tbls[i];
        for (int j = 0; j < 8; j++) {
            xsdt[36 + i * 8 + j] = (uint8_t)(v >> (j * 8));
        }
    }
    acpi_fix_checksum(xsdt, xlen, 9);
    uint8_t rsdp[36];
    finte_memset(rsdp, 0, sizeof(rsdp));
    finte_memcpy(rsdp, "RSD PTR ", 8);
    rsdp[15] = 2;
    rsdp[20] = 36;
    uint64_t xaddr = (uint64_t)(uintptr_t)xsdt;
    for (int j = 0; j < 8; j++) {
        rsdp[24 + j] = (uint8_t)(xaddr >> (j * 8));
    }
    acpi_fix_checksum(rsdp, 20, 8);
    acpi_fix_checksum(rsdp, 36, 32);
    finte_platform_defaults_arm64(&pi);
    CHECK(finte_platform_parse_acpi(rsdp, sizeof(rsdp), &pi) == 0);
    CHECK((pi.sources & FPLATFORM_SRC_ACPI) != 0);
    CHECK(pi.gic_version == 3 && pi.gicd_base == 0x08000000ull &&
          pi.gicr_base == 0x080A0000ull && pi.cpu_count == 2);
    CHECK(pi.uart_base == 0x09000000ull);
    CHECK(pi.smmu_count == 2 &&
          pi.smmus[0].base == 0x09050000ull &&
          pi.smmus[0].size == 0x20000ull &&
          (pi.smmus[0].discovery & FPLATFORM_SMMU_IORT) != 0 &&
          pi.smmus[0].event_irq == 106 &&
          pi.smmus[0].pri_irq == 107 &&
          pi.smmus[0].gerr_irq == 109 &&
          pi.smmus[0].sync_irq == 108 &&
          pi.smmus[1].base == 0x09060000ull &&
          pi.smmus[1].event_irq == 110 &&
          pi.smmus[1].pri_irq == 0 && pi.smmus[1].gerr_irq == 0 &&
          pi.smmus[1].sync_irq == 0 &&
          (pi.smmus[1].discovery & FPLATFORM_SMMU_IORT) != 0);
    CHECK(pi.pcie_ecam_base == 0x3f000000ull &&
          pi.pcie_ecam_size == 0x1000000ull &&
          pi.pcie_bus_start == 0 && pi.pcie_bus_end == 15);
    CHECK(pi.pcie_mmio_base == 0x10000000ull &&
          pi.pcie_mmio_size == 0x2eff0000ull);
    CHECK(pi.pcie_iommu_map_count == 2 &&
          pi.pcie_iommu_maps[0].input_base == 0 &&
          pi.pcie_iommu_maps[0].output_base == 0 &&
          pi.pcie_iommu_maps[0].length == 0x8000u &&
          pi.pcie_iommu_maps[0].smmu_index == 0 &&
          pi.pcie_iommu_maps[1].input_base == 0x8000u &&
          pi.pcie_iommu_maps[1].output_base == 0x8000u &&
          pi.pcie_iommu_maps[1].length == 0x8000u &&
          pi.pcie_iommu_maps[1].smmu_index == 1);
    /* Without MCFG, the DSDT PCI0 QWordMemory ECAM window is used. */
    uint8_t mcfg_entry[8];
    for (int j = 0; j < 8; j++) {
        mcfg_entry[j] = xsdt[36 + 2 * 8 + j];
        xsdt[36 + 2 * 8 + j] = 0;
    }
    acpi_fix_checksum(xsdt, xlen, 9);
    fplatform_info_t pi2;
    finte_platform_defaults_arm64(&pi2);
    CHECK(finte_platform_parse_acpi(rsdp, sizeof(rsdp), &pi2) == 0);
    CHECK(pi2.pcie_ecam_base == 0x3f000000ull &&
          pi2.pcie_ecam_size == 0x1000000ull &&
          pi2.pcie_bus_start == 0 && pi2.pcie_bus_end == 15);
    CHECK(pi2.pcie_mmio_base == 0x10000000ull &&
          pi2.pcie_mmio_size == 0x2eff0000ull);
    for (int j = 0; j < 8; j++) {
        xsdt[36 + 2 * 8 + j] = mcfg_entry[j];
    }
    acpi_fix_checksum(xsdt, xlen, 9);
    /* Malformed IORT node length fails the whole parse and leaves the
     * previous snapshot untouched. */
    iort[49] = 0; iort[50] = 0;
    acpi_fix_checksum(iort, ilen, 9);
    CHECK(finte_platform_parse_acpi(rsdp, sizeof(rsdp), &pi) < 0);
    CHECK(pi.smmus[0].base == 0x09050000ull &&
          pi.pcie_iommu_map_count == 2);
    iort[49] = 68; acpi_fix_checksum(iort, ilen, 9);
    /* Malformed MCFG bus range fails without mutating the snapshot. */
    mcfg[54] = 5; mcfg[55] = 2;
    acpi_fix_checksum(mcfg, sizeof(mcfg), 9);
    CHECK(finte_platform_parse_acpi(rsdp, sizeof(rsdp), &pi) < 0);
    CHECK(pi.pcie_ecam_base == 0x3f000000ull &&
          pi.pcie_iommu_map_count == 2 &&
          pi.pcie_iommu_maps[0].length == 0x8000u);
    mcfg[54] = 0; mcfg[55] = 15;
    acpi_fix_checksum(mcfg, sizeof(mcfg), 9);

    /* Platform init selection: DTB > ACPI > QEMU virt defaults. */
    fboot_info_t bi;
    finte_memset(&bi, 0, sizeof(bi));
    bi.flags = FINTE_BOOT_FLAG_DTB | FINTE_BOOT_FLAG_ACPI;
    bi.dtb_addr = (uint64_t)(uintptr_t)fdt;
    bi.acpi_addr = (uint64_t)(uintptr_t)rsdp;
    finte_platform_reset();
    finte_platform_init_arm64(&bi, 0);
    const fplatform_info_t *gpi = finte_platform_info();
    CHECK(gpi->initialized == 1);
    CHECK((gpi->sources & FPLATFORM_SRC_FDT) != 0);
    CHECK((gpi->sources & FPLATFORM_SRC_ACPI) == 0);
    CHECK(gpi->dtb_addr == bi.dtb_addr && gpi->acpi_addr == 0);
    CHECK(finte_strcmp(gpi->model, "test,board") == 0);
    CHECK(gpi->gic_version == 3 && gpi->gicr_base == 0x080A0000ull);
    CHECK(gpi->smmu_count == 2 &&
          gpi->smmus[0].base == 0x08080000ull &&
          gpi->smmus[1].base == 0x080C0000ull &&
          gpi->pcie_iommu_map_count == 2 &&
          gpi->pcie_iommu_maps[1].smmu_index == 1);

    bi.flags = FINTE_BOOT_FLAG_ACPI;
    finte_platform_init_arm64(&bi, 0);
    gpi = finte_platform_info();
    CHECK((gpi->sources & FPLATFORM_SRC_ACPI) != 0);
    CHECK((gpi->sources & FPLATFORM_SRC_FDT) == 0);
    CHECK(gpi->acpi_addr == bi.acpi_addr && gpi->dtb_addr == 0);
    CHECK(gpi->gic_version == 3 && gpi->gicr_base == 0x080A0000ull);
    CHECK(gpi->smmu_count == 2 &&
          gpi->smmus[0].base == 0x09050000ull &&
          gpi->smmus[1].base == 0x09060000ull &&
          gpi->smmus[0].event_irq == 106);
    CHECK(gpi->pcie_ecam_base == 0x3f000000ull &&
          gpi->pcie_mmio_base == 0x10000000ull &&
          gpi->pcie_mmio_size == 0x2eff0000ull &&
          gpi->pcie_iommu_map_count == 2 &&
          gpi->pcie_iommu_maps[0].length == 0x8000u &&
          gpi->pcie_iommu_maps[1].smmu_index == 1);
    CHECK(finte_strcmp(gpi->model, "qemu-virt-default") == 0);

    bi.flags = 0; bi.dtb_addr = 0; bi.acpi_addr = 0;
    finte_platform_init_arm64(&bi, 0);
    gpi = finte_platform_info();
    CHECK((gpi->sources & FPLATFORM_SRC_DEFAULT) != 0);
    CHECK((gpi->sources & (FPLATFORM_SRC_FDT | FPLATFORM_SRC_ACPI)) == 0);
    CHECK(gpi->gic_version == 2 && gpi->uart_base == 0x09000000ull);
    CHECK(gpi->smmu_count == 0 && gpi->pcie_iommu_map_count == 0);
    CHECK(gpi->virtio_mmio_count == FPLATFORM_MAX_VIRTIO_MMIO);

    rsdp[8] ^= 0xFF;
    CHECK(finte_platform_parse_acpi(rsdp, sizeof(rsdp), &pi) < 0);
    fdt[0] = 0;
    CHECK(finte_platform_parse_fdt(fdt, totalsize, &pi) < 0);
    finte_platform_reset();
    CHECK(finte_platform_info()->initialized == 0);
}

static void test_boot_protocol(void)
{
    fboot_info_t bi;
    finte_memset(&bi, 0, sizeof(bi));
    bi.magic = FINTE_BOOT_MAGIC;
    bi.version = FINTE_BOOT_VERSION;
    bi.header_size = FINTE_BOOT_INFO_BYTES;
    bi.total_size = FINTE_BOOT_INFO_BYTES;
    bi.arch = FINTE_BOOT_ARCH_X86_64;
    bi.platform = FINTE_BOOT_PLATFORM_BIOS;
    bi.console_type = FINTE_BOOT_CONSOLE_VGA;
    bi.kernel_base = 0x4000000;
    bi.kernel_size = 4096;
    CHECK(finte_boot_validate(&bi, FINTE_BOOT_ARCH_X86_64) == FINTE_BOOT_OK);

    bi.version = 99;
    CHECK(finte_boot_validate(&bi, FINTE_BOOT_ARCH_X86_64) ==
          FINTE_BOOT_ERR_VERSION);
    bi.version = FINTE_BOOT_VERSION;
    bi.magic = 0;
    CHECK(finte_boot_validate(&bi, FINTE_BOOT_ARCH_X86_64) ==
          FINTE_BOOT_ERR_MAGIC);
    bi.magic = FINTE_BOOT_MAGIC;

    fboot_mmap_entry_t map[1];
    map[0].base = 0x100000;
    map[0].length = 0x1000;
    map[0].type = FINTE_BOOT_MMAP_USABLE;
    map[0].flags = 0;
    bi.flags = FINTE_BOOT_FLAG_MEMMAP;
    bi.memmap_addr = (uint64_t)(uintptr_t)map;
    bi.memmap_count = 1;
    bi.memmap_desc_size = sizeof(map[0]);
    CHECK(finte_boot_validate(&bi, FINTE_BOOT_ARCH_X86_64) == FINTE_BOOT_OK);
    CHECK(finte_boot_mmap_usable(&bi, 0x100000, 0x1000) == 1);
    CHECK(finte_boot_mmap_usable(&bi, 0x101000, 0x1000) == 0);
    map[0].length = 0;
    CHECK(finte_boot_validate(&bi, FINTE_BOOT_ARCH_X86_64) ==
          FINTE_BOOT_ERR_MEMMAP);
}

static void test_abi_contract(void)
{
    _Static_assert(sizeof(finte_abi_info_t) == FINTE_ABI_INFO_SIZE,
                   "ABI info structure size");
    _Static_assert(FINTE_ABI_MAJOR == 1u && FINTE_ABI_MINOR == 0u,
                   "ABI version baseline");
    CHECK(FINTE_ABI_MAGIC == 0x46494E5445414249ull);
    CHECK(FINTE_ABI_POINTER_BITS == 64u);
    CHECK(FINTE_ABI_PAGE_SIZE == 4096u);
    CHECK(FINTE_ABI_MAX_SYSCALL == 270u);
    CHECK(FINTE_ABI_SUPPORTED_FEATURES == 0x7FFFFu);
    CHECK((FINTE_ABI_SUPPORTED_FEATURES & FINTE_ABI_FEATURE_THREADS) != 0);
    CHECK((FINTE_ABI_SUPPORTED_FEATURES &
           FINTE_ABI_FEATURE_FLOW_GROUPS) != 0);
    CHECK((FINTE_ABI_SUPPORTED_FEATURES &
           FINTE_ABI_FEATURE_THREAD_CAPS) != 0);
    CHECK((FINTE_ABI_SUPPORTED_FEATURES &
           FINTE_ABI_FEATURE_NS_MOUNTS) != 0);
    CHECK((FINTE_ABI_SUPPORTED_FEATURES &
           FINTE_ABI_FEATURE_FS_BRIDGE) != 0);
    CHECK((FINTE_ABI_SUPPORTED_FEATURES &
           FINTE_ABI_FEATURE_IPC_CAP_MSG) != 0);
    CHECK(FINTE_ABI_FS_BRIDGE_REQ_CAP == 30u);
    CHECK(FINTE_ABI_FS_BRIDGE_REP_CAP == 31u);
    CHECK(FINTE_ABI_NS_MAX_MOUNTS == FINTE_NS_MAX_MOUNTS);
    CHECK(sizeof(finte_ns_mount_spec_t) == 104u);
    CHECK(FINTE_THREAD_CREATE_RESTRICT == 1u);
    CHECK(FINTE_THREAD_CAP_ALL_SLOTS == 0xFFFFFFFFu);
    CHECK(FINTE_THREAD_CAP_ALL_RIGHTS == 0x3FFFu);
    CHECK(sizeof(finte_flow_info_t) == FINTE_ABI_FLOW_INFO_SIZE);
    CHECK(sizeof(finte_flow_info_t) == sizeof(fflow_info_t));
    CHECK(FINTE_SYS_ABI_INFO == 222 && FPROC_SYS_ABI_INFO == 222);
    CHECK(FINTE_SYS_SERVICE_AUDIT == 221);
    CHECK(FINTE_SYS_CHAN_ENDPOINT_CREATE == 218);
    CHECK(FINTE_SYS_IPC_SEND_TAG == 215 && FINTE_SYS_IPC_RECV_TAG == 216);
    CHECK(FINTE_SYS_CHAN_INFO == 217 && FINTE_SYS_CHAN_CLOSE == 219);

    /* Canonical per-syscall conformance matrix: every published syscall has
     * exactly one entry, matching ABI/kernel numbers and supporting both
     * x86_64 and arm64. */
    {
        unsigned char seen[FINTE_ABI_MAX_SYSCALL + 1];
        finte_memset(seen, 0, sizeof(seen));
        unsigned count = 0;
#define MATRIX_CHECK(name, num, arch, probe)                               \
        do {                                                               \
            CHECK((num) >= 1 && (num) <= FINTE_ABI_MAX_SYSCALL);           \
            CHECK(!seen[(num)]);                                           \
            seen[(num)] = 1;                                               \
            CHECK(FINTE_SYS_##name == (num));                              \
            CHECK(FPROC_SYS_##name == (num));                              \
            CHECK(((arch) & (FINTE_CONFORM_ARCH_X86_64 |                  \
                              FINTE_CONFORM_ARCH_ARM64)) ==                \
                  (FINTE_CONFORM_ARCH_X86_64 | FINTE_CONFORM_ARCH_ARM64)); \
            CHECK((probe) >= FINTE_CONFORM_PROBE_NEG &&                    \
                  (probe) <= FINTE_CONFORM_PROBE_CUSTOM);                  \
            count++;                                                       \
        } while (0);
        FINTE_NATIVE_SYSCALL_MATRIX(MATRIX_CHECK);
#undef MATRIX_CHECK
        CHECK(count == 101u);
    }

#define SYS_MATCH(name) CHECK(FINTE_SYS_##name == FPROC_SYS_##name)
    SYS_MATCH(WRITE);
    SYS_MATCH(READ);
    SYS_MATCH(OPEN);
    SYS_MATCH(CLOSE);
    SYS_MATCH(LSEEK);
    SYS_MATCH(MMAP);
    SYS_MATCH(MUNMAP);
    SYS_MATCH(FORK);
    SYS_MATCH(EXEC);
    SYS_MATCH(KILL);
    SYS_MATCH(SIGNAL);
    SYS_MATCH(SIGRETURN);
    SYS_MATCH(WRITE_FD);
    SYS_MATCH(SERVICE_REG);
    SYS_MATCH(SERVICE_LOOK);
    SYS_MATCH(SERVICE_UNREG);
    SYS_MATCH(DYNSVC);
    SYS_MATCH(MMAP_FILE);
    SYS_MATCH(EXEC_ARGS);
    SYS_MATCH(PIPE);
    SYS_MATCH(SYNC);
    SYS_MATCH(MINCORE);
    SYS_MATCH(MADVISE);
    SYS_MATCH(DUP);
    SYS_MATCH(DUP2);
    SYS_MATCH(CAP_DROP);
    SYS_MATCH(CAP_MASK_TYPE);
    SYS_MATCH(FS_OPEN_CRED);
    SYS_MATCH(FS_RESOLVE);
    SYS_MATCH(NS_COMPOSE);
    SYS_MATCH(FS_BIND);
    SYS_MATCH(GETITIMER);
    SYS_MATCH(ALARM);
    SYS_MATCH(SETITIMER);
    SYS_MATCH(GETPID);
    SYS_MATCH(WAITPID);
    SYS_MATCH(SIGPROCMASK);
    SYS_MATCH(SETPGID);
    SYS_MATCH(GETPGRP);
    SYS_MATCH(EXIT);
    SYS_MATCH(FCNTL);
    SYS_MATCH(SWAPON);
    SYS_MATCH(SWAPOFF);
    SYS_MATCH(TIME);
    SYS_MATCH(SLEEP);
    SYS_MATCH(YIELD);
    SYS_MATCH(IPC_SEND);
    SYS_MATCH(IPC_RECV);
    SYS_MATCH(IPC_SEND_CAP);
    SYS_MATCH(IPC_RECV_CAP);
    SYS_MATCH(CHAN_CREATE);
    SYS_MATCH(IPC_SEND_TAG);
    SYS_MATCH(IPC_RECV_TAG);
    SYS_MATCH(CHAN_INFO);
    SYS_MATCH(CHAN_ENDPOINT_CREATE);
    SYS_MATCH(CHAN_CLOSE);
    SYS_MATCH(SHM_ADDR);
    SYS_MATCH(SERVICE_AUDIT);
    SYS_MATCH(ABI_INFO);
    SYS_MATCH(FLOW_GROUP_CREATE);
    SYS_MATCH(FLOW_GROUP_ADD);
    SYS_MATCH(FLOW_GROUP_REMOVE);
    SYS_MATCH(FLOW_GROUP_COUNT);
    SYS_MATCH(FLOW_GROUP_SUSPEND);
    SYS_MATCH(FLOW_GROUP_RESUME);
    SYS_MATCH(FLOW_GROUP_TERMINATE);
    SYS_MATCH(THREAD_CREATE);
    SYS_MATCH(THREAD_JOIN);
    SYS_MATCH(THREAD_EXIT);
    SYS_MATCH(FLOW_SELF_CAP);
    SYS_MATCH(FLOW_INFO_CAP);
    SYS_MATCH(FLOW_SUSPEND_CAP);
    SYS_MATCH(FLOW_RESUME_CAP);
    SYS_MATCH(FLOW_TERMINATE_CAP);
    SYS_MATCH(THREAD_SET_TLS);
    SYS_MATCH(THREAD_GET_TLS);
    SYS_MATCH(ARENA_MAP);
    SYS_MATCH(SOCKET);
    SYS_MATCH(CONNECT);
    SYS_MATCH(SEND);
    SYS_MATCH(RECV);
    SYS_MATCH(BIND);
    SYS_MATCH(SENDTO);
    SYS_MATCH(RECVFROM);
    SYS_MATCH(FS_NS_ROOT);
    SYS_MATCH(FS_OPEN);
    SYS_MATCH(FS_STAT);
    SYS_MATCH(FD_FROM_CAP);
    SYS_MATCH(FS_RENAME);
    SYS_MATCH(FS_UNLINK);
    SYS_MATCH(DEV_COUNT);
    SYS_MATCH(DEV_INFO);
    SYS_MATCH(DEV_CLAIM);
    SYS_MATCH(DEV_MMIO_MAP);
    SYS_MATCH(DEV_DMA_ALLOC);
    SYS_MATCH(DEV_QUEUE_ALLOC);
    SYS_MATCH(DEV_IRQ_BIND);
    SYS_MATCH(DEV_IRQ_ACK);
    SYS_MATCH(DEV_FAULT_INFO);
    SYS_MATCH(DEV_RELEASE);
    SYS_MATCH(DEV_RESET);
#undef SYS_MATCH

    finte_abi_info_t info;
    finte_memset(&info, 0, sizeof(info));
    info.magic = FINTE_ABI_MAGIC;
    info.abi_major = FINTE_ABI_MAJOR;
    info.abi_minor = FINTE_ABI_MINOR;
    info.struct_size = (unsigned)sizeof(info);
    info.pointer_bits = FINTE_ABI_POINTER_BITS;
    info.page_size = FINTE_ABI_PAGE_SIZE;
    info.max_syscall = FINTE_ABI_MAX_SYSCALL;
    info.features = FINTE_ABI_SUPPORTED_FEATURES;
    CHECK(info.magic == FINTE_ABI_MAGIC && info.struct_size == 48u);
}

static void test_format(void)
{
    char buf[128];
    int n = finte_format(buf, sizeof(buf),
                         "%s %c %d %u %x %X %08x %lld %p %%",
                         "ok", 'A', -12, 42u, 0xBEEFu, 0xBEEFu,
                         0xBEEFu, -1234567890123ll, (void *)0x1234);
    CHECK(n == (int)finte_strlen(buf));
    CHECK(finte_strcmp(
              buf,
              "ok A -12 42 beef BEEF 0000beef -1234567890123 0x1234 %") == 0);
    CHECK(finte_format(buf, sizeof(buf), "%04o", 0644u) == 4);
    CHECK(finte_strcmp(buf, "0644") == 0);
}

static void t_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void t_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void t_put_ip(uint8_t *p, uint32_t ip)
{
    t_put32(p, ip);
}

static void test_net_packet_parsing(void)
{
    const uint32_t xid = 0xC0FFEE42u;
    const uint32_t lease_ip = FNET_IP(10, 0, 2, 15);
    uint8_t dhcp[300];
    finte_memset(dhcp, 0, sizeof(dhcp));
    dhcp[0] = 2; /* BOOTREPLY */
    dhcp[1] = 1;
    dhcp[2] = 6;
    t_put32(dhcp + 4, xid);
    t_put_ip(dhcp + 16, lease_ip);
    t_put_ip(dhcp + 20, FNET_IP(10, 0, 2, 2));
    dhcp[28] = 0x52; /* chaddr; the client checks this itself */
    t_put32(dhcp + 236, 0x63825363u);
    uint8_t *o = dhcp + 240;
    *o++ = 53; *o++ = 1; *o++ = 5; /* ACK */
    *o++ = 54; *o++ = 4; t_put_ip(o, FNET_IP(10, 0, 2, 2)); o += 4;
    *o++ = 1; *o++ = 4; t_put_ip(o, FNET_IP(255, 255, 255, 0)); o += 4;
    *o++ = 3; *o++ = 4; t_put_ip(o, FNET_IP(10, 0, 2, 2)); o += 4;
    *o++ = 6; *o++ = 8;
    t_put_ip(o, FNET_IP(10, 0, 2, 3)); o += 4;
    t_put_ip(o, FNET_IP(1, 1, 1, 1)); o += 4;
    *o++ = 51; *o++ = 4; t_put32(o, 86400); o += 4;
    *o++ = 255;

    fnet_dhcp_lease_t lease;
    CHECK(fnet_dhcp_parse(dhcp, sizeof(dhcp), xid, 5, &lease) == 0);
    CHECK(lease.ip == lease_ip);
    CHECK(lease.mask == FNET_IP(255, 255, 255, 0));
    CHECK(lease.gateway == FNET_IP(10, 0, 2, 2));
    CHECK(lease.server == FNET_IP(10, 0, 2, 2));
    CHECK(lease.dns_count == 2);
    CHECK(lease.dns[0] == FNET_IP(10, 0, 2, 3));
    CHECK(lease.dns[1] == FNET_IP(1, 1, 1, 1));
    CHECK(lease.lease_secs == 86400);
    CHECK(fnet_dhcp_parse(dhcp, sizeof(dhcp), xid + 1, 5, &lease) ==
          FINTE_ERR_NOENT);
    CHECK(fnet_dhcp_parse(dhcp, sizeof(dhcp), xid, 2, &lease) ==
          FINTE_ERR_NOENT);

    uint8_t query[128];
    int qlen = fnet_dns_build_query("www.example.com", 0x1234, query,
                                    sizeof(query));
    CHECK(qlen == 33);
    CHECK(query[0] == 0x12 && query[1] == 0x34);
    CHECK(query[2] == 0x01 && query[3] == 0x00);
    CHECK(query[4] == 0 && query[5] == 1);
    CHECK(finte_memcmp(query + 12,
                       "\x03www\x07" "example\x03" "com\x00", 17) == 0);

    uint8_t reply[128];
    finte_memcpy(reply, query, 12);
    t_put16(reply + 2, 0x8180); /* QR, RD, RA, NOERROR */
    t_put16(reply + 6, 1);      /* ANCOUNT */
    finte_memcpy(reply + 12, query + 12, (size_t)qlen - 12);
    uint8_t *a = reply + qlen;
    *a++ = 0xC0; *a++ = 0x0C; /* compressed name -> question */
    t_put16(a, 1); a += 2;    /* A */
    t_put16(a, 1); a += 2;    /* IN */
    t_put32(a, 60); a += 4;   /* TTL */
    t_put16(a, 4); a += 2;    /* RDLENGTH */
    t_put_ip(a, FNET_IP(93, 184, 216, 34)); a += 4;

    uint32_t ip = 0;
    CHECK(fnet_dns_parse(reply, (size_t)(a - reply), 0x1234, &ip) == 0);
    CHECK(ip == FNET_IP(93, 184, 216, 34));
    CHECK(fnet_dns_parse(reply, (size_t)(a - reply), 0x1235, &ip) ==
          FINTE_ERR_NOENT);
    t_put16(reply + 2, 0x8183); /* NXDOMAIN */
    CHECK(fnet_dns_parse(reply, (size_t)(a - reply), 0x1234, &ip) ==
          FINTE_ERR_NOENT);

    const uint8_t mac[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
    uint8_t ip6[16];
    CHECK(fnet_ip6_from_mac(mac, ip6) == 0);
    CHECK(ip6[0] == 0xFE && ip6[1] == 0x80);
    CHECK(ip6[8] == 0x02 && ip6[9] == 0x11 && ip6[10] == 0x22 &&
          ip6[11] == 0xFF && ip6[12] == 0xFE && ip6[13] == 0x33 &&
          ip6[14] == 0x44 && ip6[15] == 0x55);

    uint8_t solicited[16];
    CHECK(fnet_ip6_solicited_node(ip6, solicited) == 0);
    CHECK(solicited[0] == 0xFF && solicited[1] == 0x02);
    CHECK(solicited[11] == 0x01 && solicited[12] == 0xFF &&
          solicited[13] == 0x33 && solicited[14] == 0x44 &&
          solicited[15] == 0x55);

    uint8_t ns[32];
    CHECK(fnet_ndp_build_ns(ip6, ip6, mac, ns, sizeof(ns)) == 32);
    CHECK(ns[0] == 135 && ns[1] == 0);
    CHECK(finte_memcmp(ns + 8, ip6, 16) == 0);
    CHECK(ns[24] == 1 && ns[25] == 1 &&
          finte_memcmp(ns + 26, mac, 6) == 0);

    uint8_t na[32];
    CHECK(fnet_ndp_build_na(ip6, ip6, ip6, mac, na, sizeof(na)) == 32);
    uint8_t target[16];
    uint8_t target_mac[6];
    CHECK(fnet_ndp_parse_na(na, sizeof(na), target, target_mac) == 0);
    CHECK(finte_memcmp(target, ip6, 16) == 0);
    CHECK(finte_memcmp(target_mac, mac, 6) == 0);

    uint8_t loop6[16];
    finte_memset(loop6, 0, sizeof(loop6));
    loop6[15] = 1;
    CHECK(fnet_ip6_is_loopback(loop6));
}

struct testcase {
    const char *name;
    void (*fn)(void);
};

static const struct testcase g_tests[] = {
    { "handles/generation", test_handles },
    { "filesystem service primitives", test_fs_service_primitives },
    { "capability rights", test_cap_rights },
    { "capability grant", test_cap_grant },
    { "channel FIFO", test_channel_fifo },
    { "channel close/EOF", test_channel_close },
    { "channel cap transfer", test_channel_caps },
    { "arena allocator", test_arena },
    { "flow/thread split", test_thread_model },
    { "flow spawn/join", test_spawn },
    { "blocking channel", test_blocking },
    { "deadlock detection", test_deadlock },
    { "sleep/wake", test_sleep },
    { "fuel/throttle", test_fuel },
    { "flow wait/join", test_flow_wait },
    { "flow lifecycle", test_flow_lifecycle },
    { "flow threads/fuel", test_flow_threads },
    { "flow suspend/cancel", test_flow_suspend_cancel },
    { "flow groups", test_flow_groups },
    { "Linux persona", test_persona },
    { "no ambient authority", test_no_ambient_authority },
    { "native demo", test_demo },
    { "ANSI SGR parser", test_ansi },
    { "status text", test_status_text },
    { "boot protocol", test_boot_protocol },
    { "physical memory manager", test_pmm },
    { "PMM churn and fragmentation", test_pmm_churn },
    { "process address spaces", test_process_space },
    { "ABI contract", test_abi_contract },
    { "platform discovery", test_platform_discovery },
    { "network packet parsing", test_net_packet_parsing },
    { "formatter", test_format },
};

int finte_tests_run(void)
{
    hal_init();
    finte_init();
    printf("\nFinte %s | self-tests\n\n", FINTE_VERSION_STRING);
    for (size_t i = 0; i < sizeof(g_tests) / sizeof(g_tests[0]); i++) {
        g_test = g_tests[i].name;
        finte_reset();
        int before = g_fail;
        g_tests[i].fn();
        if (g_fail == before) {
            g_pass++;
            printf("  [ ok ] %s\n", g_test);
        } else {
            printf("  [fail] %s\n", g_test);
        }
    }
    printf("\n  %d passed, %d failed\n\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
