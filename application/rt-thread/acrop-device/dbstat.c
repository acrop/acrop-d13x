/* The application builds SQLite with SQLITE_THREADSAFE=0 and no WAL.
 * Read only the on-disk header from the shell, never call SQLite here. */
#include <rtthread.h>

#if defined(RT_USING_FINSH) && defined(RT_USING_DFS)
#include <dfs_file.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

#define DB_BASE "/data/dist/app/Databases/acrop-"

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

/* SQLITE_ENABLE_8_3_NAMES=2 shortens ".db-journal" to ".nal". */
static int journal_pending(const char *path)
{
    struct stat st;
    int rc = dfs_file_stat(path, &st);
    return rc == 0 ? st.st_size != 0 : rc != -ENOENT;
}

enum { HEADER_SIZE = 100 };

static const char *read_header(const char *path, uint8_t *header, unsigned *bytes)
{
    struct dfs_fd file = {0};
    int rc = dfs_file_open(&file, path, O_RDONLY);
    if (rc < 0)
        return rc == -ENOENT ? "missing" : "open failed";
    *bytes = file.size;
    rc = dfs_file_read(&file, header, HEADER_SIZE);
    if (dfs_file_close(&file) < 0) {
        /* DFS leaves path allocated when the LittleFS close callback fails. */
        if (file.path)
            rt_free(file.path);
        return "read/close failed";
    }
    if (rc < 0)
        return "read/close failed";
    if (!*bytes)
        return "empty";
    if (rc != HEADER_SIZE || memcmp(header, "SQLite format 3", 16) != 0)
        return "invalid header";
    return RT_NULL;
}

/* Return sizes in 512-byte units so even the smallest page is exact. */
static const char *snapshot(const char *path, const char *journal,
                            unsigned *total, unsigned *unused)
{
    uint8_t h[HEADER_SIZE], check[HEADER_SIZE];
    unsigned page_size, pages, free_pages, bytes, check_bytes;
    const char *error;

    if (fd_is_open(path) == 0 || journal_pending(journal))
        return "busy or journal present";

    /* A writer can open and close between checks. Compare two independent
     * reads without blocking the application or retrying on a busy DB. */
    error = read_header(path, h, &bytes);
    if (error)
        return error;
    error = read_header(path, check, &check_bytes);
    if (fd_is_open(path) == 0 || journal_pending(journal))
        return "busy or journal present";
    if (error)
        return error;
    if (bytes != check_bytes || memcmp(h, check, HEADER_SIZE) != 0)
        return "changed during read";
    if (h[18] != 1 || h[19] != 1)
        return "unsupported journal format";

    page_size = ((unsigned)h[16] << 8) | h[17];
    if (page_size == 1)
        page_size = 65536;
    pages = read_be32(h + 28);
    free_pages = read_be32(h + 36);
    if (page_size < 512 || (page_size & (page_size - 1)) ||
        bytes % page_size || pages != bytes / page_size || free_pages >= pages ||
        read_be32(h + 24) != read_be32(h + 92))
        return "inconsistent header/size";

    *total = bytes / 512;
    *unused = free_pages * (page_size / 512);
    return RT_NULL;
}

static void show_row(const char *name, unsigned total, unsigned unused)
{
    unsigned used = total - unused;
    rt_kprintf("%-9s %6u.%u %6u.%u %6u.%u %5u%%\n", name,
               total / 2, total % 2 * 5, unused / 2, unused % 2 * 5,
               used / 2, used % 2 * 5, (unused * 100 + total / 2) / total);
}

static int dbstat(int argc, char **argv)
{
    static const struct {
        const char *name, *path, *journal;
    } db[] = {
        {"device",   DB_BASE "device.db",   DB_BASE "device.nal"},
        {"realtime", DB_BASE "realtime.db", DB_BASE "realtime.nal"},
        {"queue",    DB_BASE "queue.db",    DB_BASE "queue.nal"},
    };
    unsigned i, count = 0, sum = 0, free_sum = 0;

    rt_kprintf("DB (KiB)     Total     Free     Used  Free%%\n");
    for (i = 0; i < sizeof(db) / sizeof(db[0]); ++i) {
        unsigned total, unused;
        const char *error = snapshot(db[i].path, db[i].journal, &total, &unused);
        if (error) {
            rt_kprintf("%-9s %s\n", db[i].name, error);
            continue;
        }
        show_row(db[i].name, total, unused);
        sum += total;
        free_sum += unused;
        ++count;
    }
    if (count)
        show_row(count == i ? "Total" : "Subtotal", sum, free_sum);
    return count == i ? 0 : -1;
}
MSH_CMD_EXPORT(dbstat, Show SQLite database and freelist sizes in KiB);
#endif
