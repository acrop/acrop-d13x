/* D133 only. Observe existing calls at link time, without changing SQLite
 * settings or the JS image. One synchronous connection per QuickJS transaction.
 * SQL, parameter values, file names and device IDs must never be logged. */
#include <rtthread.h>
#include <drivers/mtd_nor.h>
#include <aic_common.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include "../../../../acrop-cat1-device/3rd/sqlite/sqlite3.h"

#define TAG "[SQL133] "
#define WINDOW_MS 5000U

extern rt_thread_t mainThread_ptr;
static rt_thread_t volatile idle;
static volatile unsigned restart = 1;
static volatile unsigned enabled = 1;
static volatile unsigned samples, busy, app;
static unsigned last_ms, last_samples, last_busy, last_app;

enum phase {
    OPEN, PREPARE, BIND, STEP, COMMIT, CLOSE,
    FILE_OPEN, SEEK, READ, WRITE, SYNC, FILE_CLOSE, UNLINK,
    NOR_READ, NOR_WRITE, ERASE, NPHASE
};
struct cost {
    unsigned us, calls, bytes, cpu;
};
static struct {
    struct cost cost[NPHASE];
    unsigned transactions, writes, realtime, queue, errors, rc;
    unsigned wall, cpu, worst;
    const char *slow;
} window;
static struct {
    unsigned active, start, cpu, write, commit;
    const char *kind;
} tx;

/* Sample the interrupted thread once per existing 1 ms tick. No timer,
 * logging, allocation, scheduler hooks or changes to the SDK's top command. */
void __real_rt_tick_increase(void);
void __wrap_rt_tick_increase(void)
{
    if (idle && enabled) {
        rt_thread_t t = rt_thread_self();
        ++samples;
        if (t != idle) ++busy;
        if (t == mainThread_ptr) ++app;
    }
    __real_rt_tick_increase();
}

static unsigned now_us(void)
{
    return (unsigned)aic_get_time_us();
}

static int tracking(void)
{
    return tx.active && rt_thread_self() == mainThread_ptr && !rt_interrupt_get_nest();
}

static void record(enum phase phase, unsigned start, unsigned cpu, unsigned bytes)
{
    struct cost *c = &window.cost[phase];
    c->us += now_us() - start;
    c->cpu += app - cpu;
    ++c->calls;
    c->bytes += bytes;
}

static void note_rc(int rc)
{
    if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE) {
        ++window.errors;
        window.rc = (unsigned)rc;
    }
}

static void reset_window(unsigned ms)
{
    last_ms = ms;
    last_samples = samples;
    last_busy = busy;
    last_app = app;
    memset(&window, 0, sizeof(window));
}

static void report(unsigned ms)
{
    const struct cost *c = window.cost;
    unsigned sql = 0, sql_cpu = 0;
    unsigned n = samples - last_samples, b = busy - last_busy, a = app - last_app;
    unsigned i;
    for (i = OPEN; i <= CLOSE; ++i) {
        sql += c[i].us;
        sql_cpu += c[i].cpu;
    }
    /* Each line fits RT_CONSOLEBUF_SIZE. SQL includes VFS, VFS includes NOR.
     * gap includes JS serialization, conversions and callback work inside tx. */
    rt_kprintf(TAG "ms=%u span=%u ticks=%u busy=%u app=%u db=%u sql=%u\n",
               ms, ms - last_ms, n, b, a, window.cpu, sql_cpu);
    rt_kprintf(TAG "tx=%u wr=%u rt=%u q=%u err=%u rc=%u max_us=%u kind=%s\n",
               window.transactions, window.writes, window.realtime, window.queue,
               window.errors, window.rc, window.worst, window.slow);
    rt_kprintf(TAG "us total=%u gap=%u open=%u prep=%u bind=%u textB=%u\n",
               window.wall, window.wall - sql, c[OPEN].us, c[PREPARE].us,
               c[BIND].us, c[BIND].bytes);
    rt_kprintf(TAG "us step=%u commit=%u close=%u commitTicks=%u\n",
               c[STEP].us, c[COMMIT].us, c[CLOSE].us, c[COMMIT].cpu);
    rt_kprintf(TAG "vfs_us open=%u seek=%u read=%u write=%u sync=%u/%u close=%u del=%u\n",
               c[FILE_OPEN].us, c[SEEK].us, c[READ].us, c[WRITE].us,
               c[SYNC].us, c[SYNC].calls, c[FILE_CLOSE].us, c[UNLINK].us);
    rt_kprintf(TAG "vfs_B read=%u write=%u nor_B read=%u write=%u erase=%u\n",
               c[READ].bytes, c[WRITE].bytes, c[NOR_READ].bytes,
               c[NOR_WRITE].bytes, c[ERASE].bytes);
    rt_kprintf(TAG "nor_us/calls/ticks r=%u/%u/%u w=%u/%u/%u erase=%u/%u/%u\n",
               c[NOR_READ].us, c[NOR_READ].calls, c[NOR_READ].cpu,
               c[NOR_WRITE].us, c[NOR_WRITE].calls, c[NOR_WRITE].cpu,
               c[ERASE].us, c[ERASE].calls, c[ERASE].cpu);
}

static void finish(void)
{
    int saved = errno;
    unsigned elapsed = now_us() - tx.start;
    unsigned ms = (unsigned)aic_get_time_ms();
    window.cpu += app - tx.cpu;
    tx.active = 0;
    ++window.transactions;
    window.wall += elapsed;
    window.writes += tx.write;
    if (elapsed >= window.worst) {
        window.worst = elapsed;
        window.slow = tx.kind;
    }
    if (ms - last_ms >= WINDOW_MS) {
        if (enabled && !restart) report(ms);
        reset_window((unsigned)aic_get_time_ms());
    }
    errno = saved;
}

/* Acrop uses fixed SQL templates. Classify by known prefixes only. */
static void classify(const char *sql, int len)
{
    /* QuickJS passes -1. Other callers may supply a non-terminated buffer. */
    tx.commit = 0;
    if (!sql || len >= 0) return;
    tx.commit = !strncmp(sql, "END ", 4) || !strncmp(sql, "COMMIT", 6);
    if (tx.commit || !strncmp(sql, "BEGIN", 5) || !strncmp(sql, "SELECT", 6)) return;
    tx.write = 1;
    if (strstr(sql, "device_realtime")) {
        tx.kind = "realtime";
        ++window.realtime;
    } else if (strstr(sql, "device_queue")) {
        tx.kind = "queue";
        ++window.queue;
    } else {
        tx.kind = "other";
    }
}

int __real_sqlite3_open_v2(const char *, sqlite3 **, int, const char *);
int __wrap_sqlite3_open_v2(const char *path, sqlite3 **db, int flags, const char *vfs)
{
    if (!enabled || tx.active || rt_thread_self() != mainThread_ptr ||
        !vfs || strcmp(vfs, "acrop_vfs"))
        return __real_sqlite3_open_v2(path, db, flags, vfs);
    if (restart) {
        restart = 0;
        idle = rt_thread_idle_gethandler();
        rt_kprintf(TAG "on 5s: ticks=1ms, time=us, nested SQL>VFS>NOR; sqlprof 0 stops\n");
        reset_window((unsigned)aic_get_time_ms());
    }
    tx.kind = "read";
    tx.write = tx.commit = 0;
    tx.cpu = app;
    tx.start = now_us();
    tx.active = 1;
    int rc = __real_sqlite3_open_v2(path, db, flags, vfs);
    record(OPEN, tx.start, tx.cpu, 0);
    note_rc(rc);
    if (rc != SQLITE_OK) finish();
    return rc;
}

/* Preserve return values and errno. Only the one QuickJS thread updates the
 * window. The ISR above only increments independent 32-bit counters. */
#define PROBE(type, name, params, args, phase, bytes, before, after) \
    type __real_##name params;                                     \
    type __wrap_##name params                                      \
    {                                                              \
        if (!tracking()) return __real_##name args;                \
        before;                                                    \
        unsigned start = now_us(), cpu = app;                      \
        type rc = __real_##name args;                              \
        int saved = errno;                                         \
        record(phase, start, cpu, bytes);                          \
        after;                                                     \
        errno = saved;                                             \
        return rc;                                                 \
    }

PROBE(int, sqlite3_prepare_v2,
      (sqlite3 *db, const char *sql, int len, sqlite3_stmt **stmt, const char **tail),
      (db, sql, len, stmt, tail), PREPARE, 0, classify(sql, len), note_rc(rc))
PROBE(int, sqlite3_bind_text,
      (sqlite3_stmt *stmt, int idx, const char *text, int len, void (*destroy)(void *)),
      (stmt, idx, text, len, destroy), BIND, len > 0 ? (unsigned)len : 0, , note_rc(rc))
PROBE(int, sqlite3_step, (sqlite3_stmt *stmt), (stmt),
      tx.commit ? COMMIT : STEP, 0, , note_rc(rc))
PROBE(int, sqlite3_finalize, (sqlite3_stmt *stmt), (stmt), STEP, 0, , )
PROBE(int, sqlite3_close_v2, (sqlite3 *db), (db), CLOSE, 0, , note_rc(rc); finish())

PROBE(int, pal_open, (const char *path, int flags, unsigned mode),
      (path, flags, mode), FILE_OPEN, 0, , )
PROBE(int64_t, pal_lseek, (int fd, int64_t offset, int whence),
      (fd, offset, whence), SEEK, 0, , )
PROBE(int, pal_read, (int fd, void *buf, uint32_t len),
      (fd, buf, len), READ, rc > 0 ? (unsigned)rc : 0, , )
PROBE(int, pal_write, (int fd, const void *buf, uint32_t len),
      (fd, buf, len), WRITE, rc > 0 ? (unsigned)rc : 0, , )
PROBE(int, pal_fsync, (int fd), (fd), SYNC, 0, , )
PROBE(int, pal_close, (int fd), (fd), FILE_CLOSE, 0, , )
PROBE(int, pal_unlink, (const char *path), (path), UNLINK, 0, , )

PROBE(rt_size_t, rt_mtd_nor_read,
      (struct rt_mtd_nor_device *dev, rt_off_t off, rt_uint8_t *data, rt_uint32_t len),
      (dev, off, data, len), NOR_READ, rc <= len ? (unsigned)rc : 0, , )
PROBE(rt_size_t, rt_mtd_nor_write,
      (struct rt_mtd_nor_device *dev, rt_off_t off, const rt_uint8_t *data, rt_uint32_t len),
      (dev, off, data, len), NOR_WRITE, rc <= len ? (unsigned)rc : 0, , )
PROBE(rt_err_t, rt_mtd_nor_erase_block,
      (struct rt_mtd_nor_device *dev, rt_off_t off, rt_size_t len),
      (dev, off, len), ERASE, rc == RT_EOK ? (unsigned)len : 0, , )

static void sqlprof(int argc, char **argv)
{
    if (argc == 2 && (!strcmp(argv[1], "0") || !strcmp(argv[1], "1"))) {
        if (!enabled) restart = 1;
        enabled = argv[1][0] == '1';
    }
    rt_kprintf(TAG "enabled=%u (sqlprof 1/0)\n", enabled);
}
MSH_CMD_EXPORT(sqlprof, SQLite timing on or off);
