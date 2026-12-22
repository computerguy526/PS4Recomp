// cpuhog: approximate a Mac with fewer fast cores (no root; macOS has no user-level core pinning). Spins --spin busy
// threads at QOS_CLASS_USER_INTERACTIVE so the scheduler keeps them on the performance cores; the game then competes
// for what is left. --neo: spin = P-cores - 2 (MacBook Neo / A18 Pro: 2 P + 4 E cores; the laptop's 4 E-cores stay).
// The game's QoS threads are not outranked, only shared with: an approximation, CPU only (the GPU is not throttled).
// Logs every --every s: per-core load (host_processor_info: P-cores, E-cores), and with --watch PID the game's CPU
// (% of one core, proc_pidinfo PROC_PIDTASKINFO) and thread count. Prints "READY <n>" once spinning, "RELEASED <reason>".
// Exits on: SIGTERM/SIGINT/SIGHUP, --parent PID gone, --max-s, --stop FILE, thermal state serious/critical.
// Build: clang -O2 -fobjc-arc -framework Foundation cpuhog.m -o cpuhog
#import <Foundation/Foundation.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;
static atomic_int g_run = 1;
static void on_sig(int s) { (void)s; g_stop = 1; }

static void *spin(void *arg) {
    (void)arg;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    volatile uint64_t x = 1;
    while (atomic_load_explicit(&g_run, memory_order_relaxed))
        for (int i = 0; i < 100000; ++i) x = x * 6364136223846793005ull + 1442695040888963407ull;
    return NULL;
}

static int sysint(const char *name) {
    int v = 0; size_t n = sizeof(v);
    return sysctlbyname(name, &v, &n, NULL, 0) == 0 ? v : 0;
}

// per-core busy ticks and total ticks since the previous call
static int core_load(double *out, int max) {
    static unsigned long long prev_busy[64], prev_total[64];
    natural_t n = 0; processor_info_array_t info; mach_msg_type_number_t cnt;
    if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &n, &info, &cnt) != KERN_SUCCESS) return 0;
    int k = (int)n < max ? (int)n : max;
    for (int i = 0; i < k; ++i) {
        unsigned int *t = (unsigned int *)&info[i * CPU_STATE_MAX];
        unsigned long long busy = (unsigned long long)t[CPU_STATE_USER] + t[CPU_STATE_SYSTEM] + t[CPU_STATE_NICE];
        unsigned long long total = busy + t[CPU_STATE_IDLE];
        unsigned long long db = busy - prev_busy[i], dt = total - prev_total[i];
        out[i] = dt ? 100.0 * (double)db / (double)dt : 0;
        prev_busy[i] = busy; prev_total[i] = total;
    }
    vm_deallocate(mach_task_self(), (vm_address_t)info, cnt * sizeof(integer_t));
    return k;
}

int main(int argc, char **argv) {
    int nspin = -1, parent = 0, watch = 0, every = 5; double max_s = 600; const char *stop = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--spin") && i + 1 < argc) nspin = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--neo")) nspin = -2;
        else if (!strcmp(argv[i], "--parent") && i + 1 < argc) parent = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--watch") && i + 1 < argc) watch = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max-s") && i + 1 < argc) max_s = atof(argv[++i]);
        else if (!strcmp(argv[i], "--stop") && i + 1 < argc) stop = argv[++i];
        else if (!strcmp(argv[i], "--every") && i + 1 < argc) every = atoi(argv[++i]);
        else { fprintf(stderr, "usage: cpuhog --spin N|--neo [--parent PID] [--watch PID] [--max-s S] [--stop FILE] [--every S]\n"); return 2; }
    }
    const int pc = sysint("hw.perflevel0.physicalcpu"), ec = sysint("hw.perflevel1.physicalcpu");
    if (nspin == -2) nspin = pc - 2;
    if (nspin < 0 || nspin > 64) { fprintf(stderr, "cpuhog: --spin or --neo needed\n"); return 2; }
    signal(SIGTERM, on_sig); signal(SIGINT, on_sig); signal(SIGHUP, on_sig);
    alarm((unsigned)max_s + 30); // backstop: SIGALRM ends the process even if the loop below stalls
    pthread_t th[64];
    for (int i = 0; i < nspin; ++i) pthread_create(&th[i], NULL, spin, NULL);
    printf("READY %d spinners (P-cores %d, E-cores %d)\n", nspin, pc, ec); fflush(stdout);
    const char *why = "signal";
    NSDate *t0 = [NSDate date];
    double load[64]; core_load(load, 64);
    uint64_t prev_cpu = 0; double prev_t = 0;
    for (int tick = 0; !g_stop; ++tick) {
        usleep(500000);
        const double el = -[t0 timeIntervalSinceNow];
        if (parent && kill(parent, 0) != 0) { why = "parent gone"; break; }
        if (el >= max_s) { why = "max-s"; break; }
        if (stop && access(stop, F_OK) == 0) { why = "stop file"; break; }
        const NSProcessInfoThermalState ts = [[NSProcessInfo processInfo] thermalState];
        if (ts >= NSProcessInfoThermalStateSerious) { why = "thermal serious"; break; }
        if (tick % (every * 2) != every * 2 - 1) continue;
        int k = core_load(load, 64);
        // cores 0..ec-1 are the E-cores on M-series (perflevel1 first in the CPU numbering), the rest P-cores
        double es = 0, ps = 0;
        for (int i = 0; i < k; ++i) { if (i < ec) es += load[i]; else ps += load[i]; }
        printf("t=%.0f load P avg %.0f%% E avg %.0f%% thermal %ld", el, k > ec ? ps / (k - ec) : 0, ec ? es / ec : 0, (long)ts);
        if (watch) {
            struct proc_taskinfo pti;
            if (proc_pidinfo(watch, PROC_PIDTASKINFO, 0, &pti, sizeof(pti)) == (int)sizeof(pti)) {
                const uint64_t cpu = pti.pti_total_user + pti.pti_total_system; // Mach absolute units on arm64
                mach_timebase_info_data_t tb; mach_timebase_info(&tb);
                const double cpu_s = (double)cpu * tb.numer / tb.denom / 1e9;
                if (prev_t > 0) printf(" game cpu %.0f%% of one core, threads %d", 100.0 * (cpu_s - (double)prev_cpu / 1e9) / (el - prev_t), pti.pti_threadnum);
                prev_cpu = (uint64_t)(cpu_s * 1e9); prev_t = el;
            }
        }
        printf("\n"); fflush(stdout);
    }
    atomic_store(&g_run, 0);
    for (int i = 0; i < nspin; ++i) pthread_join(th[i], NULL);
    printf("RELEASED %s\n", why); fflush(stdout);
    return 0;
}
