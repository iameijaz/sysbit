/*
 * sysbit — Hardware health snapshot for robot onboard computers
 *
 * One command. One line. CPU temp, memory, disk, network, load.
 * Designed for Jetson, Raspberry Pi, and any Linux embedded target.
 *
 * Author: Ijaz Ahmed [Verbit]
 * License: MIT
 */

#define _POSIX_C_SOURCE 200112L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <linux/if.h>

#define VERSION "1.0.0"
#define MAX_IFACES 16
#define MAX_PATH   512

/* ── Colours ─────────────────────────────────────────────────── */
#define RED  "\033[0;31m"
#define YLW  "\033[0;33m"
#define GRN  "\033[0;32m"
#define BLU  "\033[0;34m"
#define CYN  "\033[0;36m"
#define DIM  "\033[2m"
#define BLD  "\033[1m"
#define RST  "\033[0m"

static int g_no_color = 0;
static int g_json     = 0;
static int g_watch    = 0;
static int g_compact  = 0;
static int g_interval = 2;   /* seconds for watch mode */

#define C(code) (g_no_color ? "" : (code))

/* ── Thresholds ──────────────────────────────────────────────── */
#define CPU_WARN   70.0
#define CPU_CRIT   90.0
#define MEM_WARN   75.0
#define MEM_CRIT   90.0
#define DISK_WARN  80.0
#define DISK_CRIT  95.0
#define TEMP_WARN  70.0
#define TEMP_CRIT  85.0

static const char *level_color(double val, double warn, double crit) {
    if (g_no_color) return "";
    if (val >= crit) return RED;
    if (val >= warn) return YLW;
    return GRN;
}

/* ── Bar renderer ────────────────────────────────────────────── */
static void print_bar(double pct, double warn, double crit, int width) {
    if (g_no_color || g_compact) return;
    int filled = (int)(pct / 100.0 * width);
    if (filled > width) filled = width;
    printf(" %s[%s", C(DIM), C(RST));
    const char *col = level_color(pct, warn, crit);
    printf("%s", col);
    for (int i = 0; i < filled; i++)  putchar('#');
    printf("%s%s", C(RST), C(DIM));
    for (int i = filled; i < width; i++) putchar('.');
    printf("%s]%s", C(RST), C(RST));
}

/* ── CPU temperature ─────────────────────────────────────────── */

typedef struct {
    char   label[64];
    double temp_c;
    int    valid;
} thermal_t;

static int read_thermal(thermal_t *zones, int max_zones) {
    int n = 0;
    char path[MAX_PATH];
    DIR *d = opendir("/sys/class/thermal");
    if (!d) return 0;

    struct dirent *e;
    while ((e = readdir(d)) && n < max_zones) {
        if (strncmp(e->d_name, "thermal_zone", 12) != 0) continue;

        snprintf(path, sizeof(path), "/sys/class/thermal/%s/temp", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        long milli = 0;
        if (fscanf(f, "%ld", &milli) == 1) {
            /* read type label */
            char type_path[MAX_PATH];
            snprintf(type_path, sizeof(type_path),
                     "/sys/class/thermal/%s/type", e->d_name);
            FILE *tf = fopen(type_path, "r");
            if (tf) {
                if (fgets(zones[n].label, sizeof(zones[n].label), tf)) {
                    /* strip newline */
                    zones[n].label[strcspn(zones[n].label, "\n")] = '\0';
                }
                fclose(tf);
            } else {
                snprintf(zones[n].label, sizeof(zones[n].label), "%.*s", (int)sizeof(zones[n].label)-1, e->d_name);
            }
            zones[n].temp_c = milli / 1000.0;
            zones[n].valid  = 1;
            n++;
        }
        fclose(f);
    }
    closedir(d);
    return n;
}

/* Find peak CPU/SoC temperature */
static double peak_cpu_temp(thermal_t *zones, int n) {
    double peak = -1.0;
    for (int i = 0; i < n; i++) {
        if (!zones[i].valid) continue;
        /* look for CPU or SoC or x86_pkg zones */
        const char *l = zones[i].label;
        int is_cpu = (strstr(l, "cpu")  || strstr(l, "CPU")  ||
                      strstr(l, "pkg")  || strstr(l, "PKG")  ||
                      strstr(l, "soc")  || strstr(l, "SOC")  ||
                      strstr(l, "x86")  || strstr(l, "Core") ||
                      strstr(l, "Tdie") || strstr(l, "Tctl"));
        if (is_cpu && zones[i].temp_c > peak) peak = zones[i].temp_c;
    }
    /* fallback: use max of all zones */
    if (peak < 0) {
        for (int i = 0; i < n; i++)
            if (zones[i].valid && zones[i].temp_c > peak)
                peak = zones[i].temp_c;
    }
    return peak;
}

/* ── CPU load ────────────────────────────────────────────────── */

typedef struct { unsigned long long user, nice, sys, idle, iow, irq, sirq, steal; } cpu_stat_t;

static int read_cpu_stat(cpu_stat_t *s) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return 0;
    int r = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &s->user, &s->nice, &s->sys, &s->idle,
                   &s->iow, &s->irq, &s->sirq, &s->steal);
    fclose(f);
    return r == 8;
}

static double cpu_usage_pct(void) {
    cpu_stat_t a, b;
    if (!read_cpu_stat(&a)) return -1.0;
    struct timespec ts = {0, 200000000L}; /* 200ms sample */
    nanosleep(&ts, NULL);
    if (!read_cpu_stat(&b)) return -1.0;

    unsigned long long da_idle  = (b.idle + b.iow)   - (a.idle + a.iow);
    unsigned long long da_total = (b.user + b.nice + b.sys + b.idle +
                                   b.iow  + b.irq  + b.sirq + b.steal) -
                                  (a.user + a.nice + a.sys + a.idle +
                                   a.iow  + a.irq  + a.sirq + a.steal);
    if (da_total == 0) return 0.0;
    return 100.0 * (1.0 - (double)da_idle / (double)da_total);
}

static int cpu_core_count(void) {
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return -1;
    int count = 0;
    char line[256];
    while (fgets(line, sizeof(line), f))
        if (strncmp(line, "processor", 9) == 0) count++;
    fclose(f);
    return count;
}

static double load_avg_1(void) {
    double load = -1.0;
    FILE *f = fopen("/proc/loadavg", "r");
    if (f) { if (fscanf(f, "%lf", &load) != 1) load = -1.0; fclose(f); }
    return load;
}

/* ── Memory ──────────────────────────────────────────────────── */

typedef struct {
    unsigned long long total, available, used, buffers, cached, swap_total, swap_used;
} mem_info_t;

static int read_meminfo(mem_info_t *m) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    memset(m, 0, sizeof(*m));
    char key[64]; unsigned long long val;
    while (fscanf(f, "%63s %llu kB\n", key, &val) == 2) {
        if      (!strcmp(key, "MemTotal:"))     m->total      = val * 1024;
        else if (!strcmp(key, "MemAvailable:")) m->available  = val * 1024;
        else if (!strcmp(key, "Buffers:"))      m->buffers    = val * 1024;
        else if (!strcmp(key, "Cached:"))       m->cached     = val * 1024;
        else if (!strcmp(key, "SwapTotal:"))    m->swap_total = val * 1024;
        else if (!strcmp(key, "SwapFree:"))     m->swap_used  = (m->swap_total > val*1024) ? m->swap_total - val*1024 : 0;
    }
    fclose(f);
    m->used = m->total - m->available;
    return m->total > 0;
}

static void format_bytes(unsigned long long b, char *out, int outsz) {
    const char *units[] = {"B","KB","MB","GB","TB"};
    int u = 0;
    double v = (double)b;
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    snprintf(out, outsz, "%.1f %s", v, units[u]);
}

/* ── Disk ────────────────────────────────────────────────────── */

typedef struct {
    char   path[MAX_PATH];
    unsigned long long total, used, avail;
} disk_info_t;

static int read_disk(const char *path, disk_info_t *d) {
    struct statvfs sv;
    if (statvfs(path, &sv) != 0) return 0;
    strncpy(d->path, path, MAX_PATH - 1);
    d->total = (unsigned long long)sv.f_blocks * sv.f_frsize;
    d->avail = (unsigned long long)sv.f_bavail * sv.f_frsize;
    d->used  = d->total - (unsigned long long)sv.f_bfree  * sv.f_frsize;
    return d->total > 0;
}

/* ── Network ─────────────────────────────────────────────────── */

typedef struct {
    char name[32];
    int  up;
    unsigned long long rx_bytes, tx_bytes;
} iface_t;

static int read_ifaces(iface_t *ifaces, int max) {
    int n = 0;
    struct ifaddrs *ifap, *ifa;
    if (getifaddrs(&ifap) != 0) return 0;

    for (ifa = ifap; ifa && n < max; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        if (ifa->ifa_addr->sa_family != AF_INET) continue;
        if (!strcmp(ifa->ifa_name, "lo")) continue;

        /* check for duplicates */
        int dup = 0;
        for (int i = 0; i < n; i++)
            if (!strcmp(ifaces[i].name, ifa->ifa_name)) { dup = 1; break; }
        if (dup) continue;

        strncpy(ifaces[n].name, ifa->ifa_name, 31);
        ifaces[n].up = (ifa->ifa_flags & IFF_UP) && (ifa->ifa_flags & IFF_RUNNING);

        /* read rx/tx bytes from /proc/net/dev */
        FILE *f = fopen("/proc/net/dev", "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                char *colon = strchr(line, ':');
                if (!colon) continue;
                char iname[32] = "";
                sscanf(line, " %31s", iname);
                iname[strcspn(iname, ":")] = '\0';
                if (strcmp(iname, ifa->ifa_name) == 0) {
                    unsigned long long rx, tx;
                    unsigned long long dummy;
                    sscanf(colon+1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu",
                           &rx, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &tx);
                    ifaces[n].rx_bytes = rx;
                    ifaces[n].tx_bytes = tx;
                    break;
                }
            }
            fclose(f);
        }
        n++;
    }
    freeifaddrs(ifap);
    return n;
}

/* ── Uptime ──────────────────────────────────────────────────── */

static void format_uptime(long secs, char *out, int sz) {
    long d = secs / 86400;
    long h = (secs % 86400) / 3600;
    long m = (secs % 3600) / 60;
    if (d > 0) snprintf(out, sz, "%ldd %ldh %ldm", d, h, m);
    else if (h > 0) snprintf(out, sz, "%ldh %ldm", h, m);
    else snprintf(out, sz, "%ldm", m);
}

/* ── GPU / Jetson specific ───────────────────────────────────── */

static double read_jetson_gpu_temp(void) {
    /* Jetson stores GPU temp in thermal zones labeled "GPU-therm" */
    thermal_t zones[32];
    int n = read_thermal(zones, 32);
    for (int i = 0; i < n; i++) {
        if (strstr(zones[i].label, "GPU") || strstr(zones[i].label, "gpu"))
            return zones[i].temp_c;
    }
    return -1.0;
}

static int read_jetson_gpu_usage(double *pct) {
    /* /sys/devices/gpu.0/load — Jetson specific */
    FILE *f = fopen("/sys/devices/gpu.0/load", "r");
    if (!f) return 0;
    int load = 0;
    if (fscanf(f, "%d", &load) != 1) { fclose(f); return 0; }
    fclose(f);
    *pct = load / 10.0;  /* Jetson reports in 0.1% units */
    return 1;
}

/* ── Output: compact one-liner ───────────────────────────────── */

static void print_compact(double cpu_pct, mem_info_t *mem, disk_info_t *disk,
                           iface_t *ifaces, int n_ifaces, double temp_c) {
    double mem_pct = mem->total > 0 ? 100.0 * mem->used / mem->total : 0;
    double disk_pct = disk->total > 0 ? 100.0 * disk->used / disk->total : 0;

    /* CPU */
    printf("%sCPU%s:%s%.0f%%%s ",
           C(DIM), C(RST), C(level_color(cpu_pct, CPU_WARN, CPU_CRIT)),
           cpu_pct, C(RST));

    /* Temp */
    if (temp_c >= 0)
        printf("%sTEMP%s:%s%.0f°C%s ",
               C(DIM), C(RST), C(level_color(temp_c, TEMP_WARN, TEMP_CRIT)),
               temp_c, C(RST));

    /* MEM */
    char mu[32], mt[32];
    format_bytes(mem->used, mu, sizeof(mu));
    format_bytes(mem->total, mt, sizeof(mt));
    printf("%sMEM%s:%s%.0f%%%s(%s/%s) ",
           C(DIM), C(RST), C(level_color(mem_pct, MEM_WARN, MEM_CRIT)),
           mem_pct, C(RST), mu, mt);

    /* DISK */
    char da[32];
    format_bytes(disk->avail, da, sizeof(da));
    printf("%sDISK%s:%s%.0f%%%s(%s free) ",
           C(DIM), C(RST), C(level_color(disk_pct, DISK_WARN, DISK_CRIT)),
           disk_pct, C(RST), da);

    /* NET */
    printf("%sNET%s:", C(DIM), C(RST));
    if (n_ifaces == 0) {
        printf("%s?%s", C(YLW), C(RST));
    } else {
        for (int i = 0; i < n_ifaces && i < 2; i++) {
            printf("%s%s%s(%s) ",
                   C(ifaces[i].up ? GRN : RED),
                   ifaces[i].name,
                   C(RST),
                   ifaces[i].up ? "up" : "down");
        }
    }
    printf("\n");
}

/* ── Output: full table ──────────────────────────────────────── */

static void print_full(double cpu_pct, int n_cores, double load,
                       mem_info_t *mem, disk_info_t *disk,
                       iface_t *ifaces, int n_ifaces,
                       thermal_t *zones, int n_zones,
                       double temp_c, long uptime_s) {
    char uptime_str[64];
    format_uptime(uptime_s, uptime_str, sizeof(uptime_str));

    struct utsname un;
    uname(&un);

    /* Header */
    printf("%ssysbit%s v%s  %s%s  %s%s%s\n",
           C(BLU), C(RST), VERSION,
           C(DIM), un.nodename, un.machine, C(RST), "");
    printf("%s────────────────────────────────────────%s\n", C(DIM), C(RST));

    /* CPU */
    double mem_pct  = mem->total  > 0 ? 100.0 * mem->used  / mem->total  : 0;
    double disk_pct = disk->total > 0 ? 100.0 * disk->used / disk->total : 0;

    printf("  %sCPU%s   ", C(DIM), C(RST));
    printf("%s%5.1f%%%s", C(level_color(cpu_pct, CPU_WARN, CPU_CRIT)), cpu_pct, C(RST));
    print_bar(cpu_pct, CPU_WARN, CPU_CRIT, 20);
    if (n_cores > 0)
        printf("  %s%d cores  load %.2f%s", C(DIM), n_cores, load, C(RST));
    printf("\n");

    /* Temperature */
    if (temp_c >= 0) {
        printf("  %sTEMP%s  ", C(DIM), C(RST));
        printf("%s%5.1f°C%s", C(level_color(temp_c, TEMP_WARN, TEMP_CRIT)), temp_c, C(RST));
        print_bar(temp_c / 100.0 * 100.0, TEMP_WARN, TEMP_CRIT, 20);

        /* GPU temp (Jetson) */
        double gpu_t = read_jetson_gpu_temp();
        if (gpu_t >= 0)
            printf("  %sGPU %.1f°C%s", C(DIM), gpu_t, C(RST));
        printf("\n");

        /* Extra thermal zones in verbose */
        if (n_zones > 1) {
            for (int i = 0; i < n_zones && i < 4; i++) {
                if (!zones[i].valid) continue;
                printf("  %s       %-20s %.1f°C%s\n",
                       C(DIM), zones[i].label, zones[i].temp_c, C(RST));
            }
        }
    }

    /* Memory */
    char mu[32], mt[32], ms[32], mst[32];
    format_bytes(mem->used,  mu, sizeof(mu));
    format_bytes(mem->total, mt, sizeof(mt));
    printf("  %sMEM%s   ", C(DIM), C(RST));
    printf("%s%5.1f%%%s", C(level_color(mem_pct, MEM_WARN, MEM_CRIT)), mem_pct, C(RST));
    print_bar(mem_pct, MEM_WARN, MEM_CRIT, 20);
    printf("  %s%s / %s%s\n", C(DIM), mu, mt, C(RST));

    if (mem->swap_total > 0) {
        double swap_pct = 100.0 * mem->swap_used / mem->swap_total;
        format_bytes(mem->swap_used,  ms,  sizeof(ms));
        format_bytes(mem->swap_total, mst, sizeof(mst));
        printf("  %sSWAP%s  %s%5.1f%%%s",
               C(DIM), C(RST), C(level_color(swap_pct, 50, 80)), swap_pct, C(RST));
        print_bar(swap_pct, 50, 80, 20);
        printf("  %s%s / %s%s\n", C(DIM), ms, mst, C(RST));
    }

    /* Disk */
    char da[32], dt[32];
    format_bytes(disk->avail, da, sizeof(da));
    format_bytes(disk->total, dt, sizeof(dt));
    printf("  %sDISK%s  ", C(DIM), C(RST));
    printf("%s%5.1f%%%s", C(level_color(disk_pct, DISK_WARN, DISK_CRIT)), disk_pct, C(RST));
    print_bar(disk_pct, DISK_WARN, DISK_CRIT, 20);
    printf("  %s%s free of %s  (%s)%s\n", C(DIM), da, dt, disk->path, C(RST));

    /* Network */
    printf("  %sNET%s\n", C(DIM), C(RST));
    if (n_ifaces == 0) {
        printf("    %sno active interfaces%s\n", C(DIM), C(RST));
    } else {
        for (int i = 0; i < n_ifaces; i++) {
            char rx[32], tx[32];
            format_bytes(ifaces[i].rx_bytes, rx, sizeof(rx));
            format_bytes(ifaces[i].tx_bytes, tx, sizeof(tx));
            printf("    %s%-12s%s %s%-4s%s  %s↓%s %s  %s↑%s %s\n",
                   C(DIM), ifaces[i].name, C(RST),
                   C(ifaces[i].up ? GRN : RED),
                   ifaces[i].up ? "up" : "down", C(RST),
                   C(DIM), C(RST), rx,
                   C(DIM), C(RST), tx);
        }
    }

    /* GPU usage (Jetson) */
    double gpu_pct = 0;
    if (read_jetson_gpu_usage(&gpu_pct)) {
        printf("  %sGPU%s   ", C(DIM), C(RST));
        printf("%s%5.1f%%%s", C(level_color(gpu_pct, 70, 90)), gpu_pct, C(RST));
        print_bar(gpu_pct, 70, 90, 20);
        printf("\n");
    }

    /* Uptime */
    printf("\n  %suptime  %s%s\n", C(DIM), uptime_str, C(RST));
}

/* ── Output: JSON ────────────────────────────────────────────── */

static void print_json(double cpu_pct, int n_cores, double load,
                       mem_info_t *mem, disk_info_t *disk,
                       iface_t *ifaces, int n_ifaces,
                       double temp_c, long uptime_s) {
    double mem_pct  = mem->total  > 0 ? 100.0 * mem->used  / mem->total  : 0;
    double disk_pct = disk->total > 0 ? 100.0 * disk->used / disk->total : 0;

    printf("{\n");
    printf("  \"cpu\": { \"usage_pct\": %.1f, \"cores\": %d, \"load_1m\": %.2f },\n",
           cpu_pct, n_cores, load);
    if (temp_c >= 0)
        printf("  \"temp_c\": %.1f,\n", temp_c);
    printf("  \"memory\": { \"used_pct\": %.1f, \"used\": %llu, \"total\": %llu },\n",
           mem_pct, mem->used, mem->total);
    printf("  \"disk\": { \"used_pct\": %.1f, \"avail\": %llu, \"total\": %llu, \"path\": \"%s\" },\n",
           disk_pct, disk->avail, disk->total, disk->path);
    printf("  \"network\": [\n");
    for (int i = 0; i < n_ifaces; i++) {
        printf("    { \"name\": \"%s\", \"up\": %s, \"rx_bytes\": %llu, \"tx_bytes\": %llu }%s\n",
               ifaces[i].name, ifaces[i].up ? "true" : "false",
               ifaces[i].rx_bytes, ifaces[i].tx_bytes,
               i < n_ifaces - 1 ? "," : "");
    }
    printf("  ],\n");
    printf("  \"uptime_s\": %ld\n", uptime_s);
    printf("}\n");
}

/* ── Usage ───────────────────────────────────────────────────── */

static void usage(const char *prog) {
    printf(
        "sysbit v%s — Hardware health snapshot\n\n"
        "Usage: %s [options]\n\n"
        "Options:\n"
        "  -c, --compact       One-line output (default: full table)\n"
        "  -j, --json          JSON output\n"
        "  -w, --watch [s]     Refresh every N seconds (default: 2)\n"
        "  -d, --disk <path>   Disk path to check (default: /)\n"
        "  --no-color          Disable colour output\n"
        "  --version           Print version\n"
        "  --help              Show this help\n\n"
        "Examples:\n"
        "  sysbit                    # full health table\n"
        "  sysbit -c                 # one-liner\n"
        "  sysbit -j                 # JSON for logging\n"
        "  sysbit -w 5               # refresh every 5s\n"
        "  sysbit -j | tee health.log\n"
        "  watch -n 1 sysbit -c      # compact live view\n\n"
        "Color coding:\n"
        "  %sGreen%s  = normal\n"
        "  %sYellow%s = warning\n"
        "  %sRed%s    = critical\n",
        VERSION, prog,
        GRN, RST, YLW, RST, RED, RST
    );
}

/* ── Main ────────────────────────────────────────────────────── */

int main(int argc, char *argv[]) {
    const char *disk_path = "/";

    for (int i = 1; i < argc; i++) {
        if      (!strcmp(argv[i], "--help")    || !strcmp(argv[i], "-h")) { usage(argv[0]); return 0; }
        else if (!strcmp(argv[i], "--version"))  { printf("sysbit v%s\n", VERSION); return 0; }
        else if (!strcmp(argv[i], "--compact") || !strcmp(argv[i], "-c")) { g_compact = 1; }
        else if (!strcmp(argv[i], "--json")    || !strcmp(argv[i], "-j")) { g_json    = 1; }
        else if (!strcmp(argv[i], "--no-color"))  { g_no_color = 1; }
        else if (!strcmp(argv[i], "--watch")   || !strcmp(argv[i], "-w")) {
            g_watch = 1;
            if (i+1 < argc && argv[i+1][0] != '-') {
                g_interval = atoi(argv[++i]);
                if (g_interval < 1) g_interval = 1;
            }
        }
        else if (!strcmp(argv[i], "--disk")    || !strcmp(argv[i], "-d")) {
            if (++i >= argc) { fprintf(stderr, "--disk needs a path\n"); return 1; }
            disk_path = argv[i];
        }
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }

    do {
        /* collect all data */
        double    cpu_pct  = cpu_usage_pct();
        int       n_cores  = cpu_core_count();
        double    load     = load_avg_1();
        mem_info_t mem;   memset(&mem, 0, sizeof(mem)); read_meminfo(&mem);
        disk_info_t disk; read_disk(disk_path, &disk);

        iface_t ifaces[MAX_IFACES];
        int n_ifaces = read_ifaces(ifaces, MAX_IFACES);

        thermal_t zones[32];
        int n_zones = read_thermal(zones, 32);
        double temp_c = peak_cpu_temp(zones, n_zones);

        struct sysinfo si;
        long uptime_s = (sysinfo(&si) == 0) ? si.uptime : 0;

        if (g_watch && !g_json) {
            /* clear screen */
            printf("\033[2J\033[H");
        }

        if (g_json) {
            print_json(cpu_pct, n_cores, load, &mem, &disk,
                       ifaces, n_ifaces, temp_c, uptime_s);
        } else if (g_compact) {
            print_compact(cpu_pct, &mem, &disk, ifaces, n_ifaces, temp_c);
        } else {
            print_full(cpu_pct, n_cores, load, &mem, &disk,
                       ifaces, n_ifaces, zones, n_zones, temp_c, uptime_s);
        }
        fflush(stdout);

        if (g_watch) {
            struct timespec ts = {g_interval, 0};
            nanosleep(&ts, NULL);
        }
    } while (g_watch);

    return 0;
}
