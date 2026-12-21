// SPDX-License-Identifier: GPL-2.0-or-later
// The host scheduling class of a guest thread, by the name the title gives it.
//
// The PS4 pins a title's threads to its cores; here the host places them. The threads that submit
// command buffers and the encoder are raised (gnm_raise_submit_thread_qos), and a thread left at the
// default class goes behind all of them, at worst to an efficiency core. Job workers that never submit
// and the threads that read and decode files are named here.
//
//   PS4_GUEST_WORKER_QOS   class of NdJobWorkerThread* (default: initiated)
//   PS4_GUEST_LOADER_QOS   class of the file threads, SceFios* (Sony's file library: reads, zlib) and
//                          "Resource Loading" (default: unchanged)
//   PS4_GUEST_WORKER_NAMES  more name prefixes of job workers, comma-separated (a title profile word: e.g.
//                          "Job Thread,HavokWorkerThread"); they get the worker class
//   PS4_GUEST_LOADER_NAMES  more name prefixes of file threads, comma-separated; they get the loader class
//   PS4_GUEST_QOS_LOG=1     each named guest thread's class, once at its start
// Values: utility, initiated, interactive, default (unchanged).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

typedef enum { PS4_QOS_UNCHANGED = 0, PS4_QOS_UTILITY, PS4_QOS_INITIATED, PS4_QOS_INTERACTIVE } Ps4GuestQos;

static inline Ps4GuestQos ps4_guest_qos_parse(const char *v) {
  if (!v) return PS4_QOS_UNCHANGED;
  if (strcmp(v, "utility") == 0) return PS4_QOS_UTILITY;
  if (strcmp(v, "initiated") == 0) return PS4_QOS_INITIATED;
  if (strcmp(v, "interactive") == 0) return PS4_QOS_INTERACTIVE;
  return PS4_QOS_UNCHANGED;
}

static inline bool ps4_guest_qos_prefix(const char *name, const char *prefix) {
  return strncmp(name, prefix, strlen(prefix)) == 0;
}

// Does name start with one of the comma-separated prefixes of list (NULL or empty: none)?
static inline bool ps4_guest_qos_in_list(const char *name, const char *list) {
  if (!list) return false;
  for (const char *p = list; *p;) {
    const char *e = strchr(p, ',');
    const size_t n = e ? (size_t)(e - p) : strlen(p);
    if (n && strncmp(name, p, n) == 0) return true;
    if (!e) break;
    p = e + 1;
  }
  return false;
}

// worker, loader: the class variables' values; worker_names, loader_names: the extra prefix lists; NULL where unset.
static inline Ps4GuestQos ps4_guest_thread_qos_named(const char *name, const char *worker, const char *loader,
                                                     const char *worker_names, const char *loader_names) {
  if (!name) return PS4_QOS_UNCHANGED;
  if (ps4_guest_qos_prefix(name, "NdJobWorkerThread") || ps4_guest_qos_in_list(name, worker_names))
    return ps4_guest_qos_parse(worker && worker[0] ? worker : "initiated");
  if (ps4_guest_qos_prefix(name, "SceFios") || ps4_guest_qos_prefix(name, "Resource Loading") ||
      ps4_guest_qos_in_list(name, loader_names))
    return ps4_guest_qos_parse(loader);
  return PS4_QOS_UNCHANGED;
}

static inline Ps4GuestQos ps4_guest_thread_qos(const char *name, const char *worker, const char *loader) {
  return ps4_guest_thread_qos_named(name, worker, loader, NULL, NULL);
}
