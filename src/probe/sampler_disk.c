/* Disk I/O (IOBlockStorageDriver / /proc/diskstats), root capacity, and internal NVMe SMART. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include "counter.h"
#include "sampler.h"
#include "sampler_internal.h"

static inline double now_seconds(void) { return probe_now_seconds(); }
static inline int64_t clamp_i64(uint64_t v) { return probe_clamp_i64(v); }
#if !defined(__APPLE__)
static inline uint64_t hash_name(const char *name) { return probe_hash_name(name); }
#endif
static inline int counter_update(ProbeCounterState *st, const ProbeSample *samples,
                                 int n, double now,
                                 int64_t *rate_in, int64_t *rate_out,
                                 uint64_t *sess_in, uint64_t *sess_out) {
    return probe_counter_update(st, samples, n, now, rate_in, rate_out, sess_in, sess_out);
}

static ProbeCounterState disk_state;
static int disk_available = 0;
static int64_t disk_read = -1, disk_write = -1;
static int64_t disk_sess_read = -1, disk_sess_write = -1;
static double last_disk_refresh = -1000.0;
static int64_t root_total = -1, root_used = -1, root_avail = -1;
static double last_root_refresh = -1000.0;
static int64_t diag_disk_ms = -1;
static int smart_available = 0;
static int64_t smart_status_ok = -1, smart_critical_warning = -1;
static int64_t smart_percentage_used = -1, smart_wear_remaining = -1;
static int64_t smart_spare = -1, smart_spare_threshold = -1;
static int64_t smart_media_errors = -1;
static int64_t smart_written_tb_x100 = -1, smart_read_tb_x100 = -1;
static int64_t smart_temp_c_x10 = -1;
static int64_t smart_power_cycles = -1, smart_power_on_hours = -1;
static char smart_model[64] = "";
static double last_smart_refresh = -1000.0;
static int64_t diag_smart_ms = -1;

static void refresh_root_capacity(double now) {
    if (now - last_root_refresh < 30.0) return; /* capacity is slow-moving */
    last_root_refresh = now;
    struct statvfs v;
    root_total = root_used = root_avail = -1;
    if (statvfs("/", &v) != 0 || v.f_frsize == 0) return;
    __int128 total = (__int128)v.f_blocks * v.f_frsize;
    __int128 avail = (__int128)v.f_bavail * v.f_frsize;
    if (total <= 0 || avail < 0 || avail > total) return;
    root_total = clamp_i64((uint64_t)total);
    root_avail = clamp_i64((uint64_t)avail);
    root_used = root_total - root_avail; /* df-style; includes APFS purgeable */
}

#if defined(__APPLE__)
#include <CoreFoundation/CFPlugInCOM.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
static inline int cfnumber_i64(CFTypeRef ref, int64_t *out) { return probe_cfnumber_i64(ref, out); }
static int cfstring_equals(CFTypeRef ref, CFStringRef expected) {
    return ref && CFGetTypeID(ref) == CFStringGetTypeID() &&
           CFStringCompare((CFStringRef)ref, expected, 0) == kCFCompareEqualTo;
}
/* Copy a CFString into a fixed buffer, trimming the space padding
 * registry model strings carry. 0 (buffer emptied) for non-strings
 * and blank values. Mirrors MiniMonitor. */
static int copy_cfstring(CFTypeRef ref, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!ref || CFGetTypeID(ref) != CFStringGetTypeID()) return 0;
    CFStringRef str = (CFStringRef)ref;
    CFIndex used = 0;
    CFIndex converted = CFStringGetBytes(
        str, CFRangeMake(0, CFStringGetLength(str)), kCFStringEncodingUTF8,
        0, false, (UInt8 *)out, (CFIndex)cap - 1, &used);
    if (converted <= 0 || used <= 0) { out[0] = '\0'; return 0; }
    out[used] = '\0';
    char *start = out;
    while (*start == ' ') start++;
    char *end = start + strlen(start);
    while (end > start && end[-1] == ' ') end--;
    *end = '\0';
    if (start != out) memmove(out, start, strlen(start) + 1);
    return out[0] != '\0';
}
static int is_virtual_driver(io_registry_entry_t entry) {
    io_registry_entry_t parent = 0;
    if (IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent) == KERN_SUCCESS && parent != 0) {
        int is_img = IOObjectConformsTo(parent, "AppleDiskImageDevice") ||
                     IOObjectConformsTo(parent, "IOHDIXHDDrive");
        IOObjectRelease(parent);
        if (is_img) return 1;
    }
    CFTypeRef proto = IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, CFSTR(kIOPropertyProtocolCharacteristicsKey),
        kCFAllocatorDefault, kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (proto) {
        int is_virtual = 0;
        if (CFGetTypeID(proto) == CFDictionaryGetTypeID()) {
            CFTypeRef interconnect = CFDictionaryGetValue(
                (CFDictionaryRef)proto,
                CFSTR(kIOPropertyPhysicalInterconnectTypeKey));
            is_virtual = cfstring_equals(
                interconnect, CFSTR(kIOPropertyPhysicalInterconnectTypeVirtual));
        }
        CFRelease(proto);
        if (is_virtual) return 1;
    }
    return 0;
}
/* Virtual verdict per registry entry ID: the recursive parent
 * property search is the expensive part and a driver's identity does
 * not change while it exists, so it runs once per driver, not per
 * tick. Counter enumeration itself stays per tick for honest rates,
 * matching MiniMonitor Detailed mode. */
typedef struct { uint64_t id; int virtual; } VirtEnt;
static VirtEnt virt_cache[64];
static int virt_cache_count = 0;
static int cached_is_virtual(io_registry_entry_t entry, uint64_t id) {
    for (int i = 0; i < virt_cache_count; i++)
        if (virt_cache[i].id == id) return virt_cache[i].virtual;
    int v = is_virtual_driver(entry);
    if (virt_cache_count >= 64) {
        memmove(&virt_cache[0], &virt_cache[1],
                sizeof(VirtEnt) * 63);
        virt_cache_count = 63;
    }
    virt_cache[virt_cache_count].id = id;
    virt_cache[virt_cache_count].virtual = v;
    virt_cache_count++;
    return v;
}
int64_t probe_disk_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_disk_refresh < 0.4) return disk_available ? 1 : 0;
    last_disk_refresh = now;
    refresh_root_capacity(now);
    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(PROBE_IO_MAIN_PORT,
            IOServiceMatching("IOBlockStorageDriver"), &iter) != KERN_SUCCESS) {
        disk_available = 0; disk_read = disk_write = -1;
        disk_state.has_baseline = 0;
        return 0;
    }
    ProbeSample samples[PROBE_MAX_ENTS];
    int n = 0, ok = 1;
    io_registry_entry_t entry = 0;
    while ((entry = IOIteratorNext(iter)) != 0) {
        uint64_t registry_id = 0;
        int have_id =
            IORegistryEntryGetRegistryEntryID(entry, &registry_id) == KERN_SUCCESS &&
            registry_id != 0;
        if (ok && !have_id) ok = 0; /* unidentifiable driver: no partial sum */
        if (ok && have_id && !cached_is_virtual(entry, registry_id)) {
            int64_t read_bytes = 0, write_bytes = 0;
            int readable = 0;
            CFTypeRef stats = IORegistryEntryCreateCFProperty(
                entry, CFSTR(kIOBlockStorageDriverStatisticsKey),
                kCFAllocatorDefault, 0);
            if (stats && CFGetTypeID(stats) == CFDictionaryGetTypeID()) {
                CFDictionaryRef dict = (CFDictionaryRef)stats;
                readable =
                    cfnumber_i64(CFDictionaryGetValue(dict,
                        CFSTR(kIOBlockStorageDriverStatisticsBytesReadKey)),
                        &read_bytes) && read_bytes >= 0 &&
                    cfnumber_i64(CFDictionaryGetValue(dict,
                        CFSTR(kIOBlockStorageDriverStatisticsBytesWrittenKey)),
                        &write_bytes) && write_bytes >= 0;
            } else {
                readable = 0;
            }
            if (stats) CFRelease(stats);
            if (!readable || n >= PROBE_MAX_ENTS) {
                ok = 0; /* partial sum would be a fabrication */
            } else {
                samples[n].id = registry_id;
                samples[n].in = (uint64_t)read_bytes;
                samples[n].out = (uint64_t)write_bytes;
                n++;
            }
        }
        IOObjectRelease(entry);
    }
    IOObjectRelease(iter);
    if (!ok || n == 0) {
        disk_available = 0; disk_read = disk_write = -1;
        disk_state.has_baseline = 0;
        return 0;
    }
    uint64_t si = 0, so = 0;
    counter_update(&disk_state, samples, n, now,
                   &disk_read, &disk_write, &si, &so);
    disk_sess_read = clamp_i64(si);
    disk_sess_write = clamp_i64(so);
    disk_available = 1;
    double done = now_seconds();
    if (done >= now) diag_disk_ms = (int64_t)((done - now) * 1000.0);
    return 1;
}

/* ---- v6: internal NVMe SMART ----
 * Bound to the internal SSD only, following MiniMonitor: candidates
 * from the "NVMe SMART Capable" property match, IONVMeBlockStorage-
 * Device, and AppleANS3NVMeController are filtered by Protocol
 * Characteristics location Internal (searched through parents, with
 * the controller's top-level location/interconnect as fallback),
 * deduplicated by registry ID, grouped by ancestor/descendant so
 * controller + block device count as one drive. An external NVMe
 * can never win; several distinct internal drives are accepted
 * only when exactly one group is Apple Fabric, else unavailable.
 * The serial number property is deliberately never read. */
#define PROBE_NVME_SMART_USER_CLIENT_TYPE_ID \
    CFUUIDGetConstantUUIDWithBytes(NULL, 0xAA, 0x0F, 0xA6, 0xF9, 0xC2, \
        0xD6, 0x45, 0x7F, 0xB1, 0x0B, 0x59, 0xA1, 0x32, 0x53, 0x29, 0x2F)
#define PROBE_NVME_SMART_INTERFACE_ID \
    CFUUIDGetConstantUUIDWithBytes(NULL, 0xCC, 0xD1, 0xDB, 0x19, 0xFD, \
        0x9A, 0x4D, 0xAF, 0xBF, 0x95, 0x12, 0x45, 0x4B, 0x23, 0x0A, 0xB6)

#pragma pack(push, 1)
typedef struct {
    uint8_t  CRITICAL_WARNING;
    uint16_t TEMPERATURE;
    uint8_t  AVAILABLE_SPARE;
    uint8_t  AVAILABLE_SPARE_THRESHOLD;
    uint8_t  PERCENTAGE_USED;
    uint8_t  RESERVED1[26];
    uint64_t DATA_UNITS_READ[2];
    uint64_t DATA_UNITS_WRITTEN[2];
    uint64_t HOST_READ_COMMANDS[2];
    uint64_t HOST_WRITE_COMMANDS[2];
    uint64_t CONTROLLER_BUSY_TIME[2];
    uint64_t POWER_CYCLES[2];
    uint64_t POWER_ON_HOURS[2];
    uint64_t UNSAFE_SHUTDOWNS[2];
    uint64_t MEDIA_ERRORS[2];
    uint64_t NUM_ERROR_INFO_LOG_ENTRIES[2];
    uint8_t  RESERVED2[320];
} ProbeNVMeSMARTData;
#pragma pack(pop)
_Static_assert(sizeof(ProbeNVMeSMARTData) == 512,
               "NVMe SMART data struct must be 512 bytes");

typedef struct {
    IUNKNOWN_C_GUTS;
    UInt16 version;
    UInt16 revision;
    IOReturn (*SMARTReadData)(void *interface, ProbeNVMeSMARTData *data);
} ProbeIONVMeSMARTInterface;

#define PROBE_MAX_SMART_CANDIDATES 16
typedef struct {
    io_service_t service;
    uint64_t registry_id;
    int priority; /* 0 SMART-capable, 1 block device, 2 controller */
    int is_apple_fabric;
    char model[64];
} SmartCandidate;

static CFTypeRef search_registry_property(io_registry_entry_t entry,
                                          CFStringRef key) {
    return IORegistryEntrySearchCFProperty(
        entry, kIOServicePlane, key, kCFAllocatorDefault,
        kIORegistryIterateRecursively | kIORegistryIterateParents);
}

static void smart_candidate_metadata(io_service_t svc, int *out_internal,
                                     int *out_apple_fabric,
                                     char model[64]) {
    *out_internal = 0;
    *out_apple_fabric = 0;
    model[0] = '\0';
    int location_found = 0, interconnect_found = 0;
    CFTypeRef proto = search_registry_property(
        svc, CFSTR(kIOPropertyProtocolCharacteristicsKey));
    if (proto) {
        if (CFGetTypeID(proto) == CFDictionaryGetTypeID()) {
            CFDictionaryRef dict = (CFDictionaryRef)proto;
            CFTypeRef location = CFDictionaryGetValue(
                dict, CFSTR(kIOPropertyPhysicalInterconnectLocationKey));
            if (location && CFGetTypeID(location) == CFStringGetTypeID()) {
                location_found = 1;
                *out_internal = cfstring_equals(
                    location, CFSTR(kIOPropertyInternalKey));
            }
            CFTypeRef interconnect = CFDictionaryGetValue(
                dict, CFSTR(kIOPropertyPhysicalInterconnectTypeKey));
            if (interconnect &&
                CFGetTypeID(interconnect) == CFStringGetTypeID()) {
                interconnect_found = 1;
                *out_apple_fabric =
                    cfstring_equals(interconnect, CFSTR("Apple Fabric"));
            }
        }
        CFRelease(proto);
    }
    if (!location_found) {
        CFTypeRef location = search_registry_property(
            svc, CFSTR(kIOPropertyPhysicalInterconnectLocationKey));
        if (location) {
            *out_internal =
                cfstring_equals(location, CFSTR(kIOPropertyInternalKey));
            CFRelease(location);
        }
    }
    if (!interconnect_found) {
        CFTypeRef interconnect = search_registry_property(
            svc, CFSTR(kIOPropertyPhysicalInterconnectTypeKey));
        if (interconnect) {
            *out_apple_fabric =
                cfstring_equals(interconnect, CFSTR("Apple Fabric"));
            CFRelease(interconnect);
        }
    }
    CFTypeRef device = search_registry_property(
        svc, CFSTR(kIOPropertyDeviceCharacteristicsKey));
    if (device) {
        if (CFGetTypeID(device) == CFDictionaryGetTypeID()) {
            copy_cfstring(CFDictionaryGetValue(
                (CFDictionaryRef)device, CFSTR(kIOPropertyProductNameKey)),
                model, 64);
        }
        CFRelease(device);
    }
    if (model[0] == '\0') {
        CFTypeRef model_ref =
            search_registry_property(svc, CFSTR("Model Number"));
        if (model_ref) {
            copy_cfstring(model_ref, model, 64);
            CFRelease(model_ref);
        }
    }
}

static int registry_entry_has_ancestor(io_registry_entry_t entry,
                                       uint64_t ancestor_id) {
    io_registry_entry_t current = entry;
    int release_current = 0, found = 0;
    for (int depth = 0; depth < 64; depth++) {
        io_registry_entry_t parent = 0;
        if (IORegistryEntryGetParentEntry(current, kIOServicePlane,
                                          &parent) != KERN_SUCCESS ||
            parent == 0)
            break;
        if (release_current) IOObjectRelease(current);
        current = parent;
        release_current = 1;
        uint64_t id = 0;
        if (IORegistryEntryGetRegistryEntryID(current, &id) ==
                KERN_SUCCESS &&
            id == ancestor_id) {
            found = 1;
            break;
        }
    }
    if (release_current) IOObjectRelease(current);
    return found;
}

/* Collect internal candidates from one matching source (dictionary
 * consumed). 0 = identity/overflow trouble: caller reports
 * unavailable instead of using a partial candidate set. */
static int collect_smart_candidates(CFMutableDictionaryRef matching,
                                    int priority,
                                    SmartCandidate *candidates,
                                    int *count) {
    if (!matching) return 0;
    io_iterator_t iter = 0;
    if (IOServiceGetMatchingServices(PROBE_IO_MAIN_PORT, matching,
                                     &iter) != KERN_SUCCESS)
        return 0;
    int ok = 1;
    io_service_t svc = 0;
    while ((svc = IOIteratorNext(iter)) != 0) {
        if (!ok) { IOObjectRelease(svc); continue; }
        /* Dedup by registry ID before the metadata walk: the same
         * service arrives from up to 3 matching sources, and metadata
         * (recursive parent property searches) is the expensive part.
         * A duplicate only needs metadata when it can still contribute
         * fabric/model info the stored candidate lacks. */
        uint64_t registry_id = 0;
        int have_id = IORegistryEntryGetRegistryEntryID(
                          svc, &registry_id) == KERN_SUCCESS &&
                      registry_id != 0;
        SmartCandidate *existing = NULL;
        if (have_id) {
            for (int i = 0; i < *count; i++)
                if (candidates[i].registry_id == registry_id)
                    existing = &candidates[i];
        }
        if (existing && existing->is_apple_fabric &&
            existing->model[0] != '\0') {
            IOObjectRelease(svc);
            continue;
        }
        int is_internal = 0, is_apple_fabric = 0;
        char model[64];
        smart_candidate_metadata(svc, &is_internal, &is_apple_fabric,
                                 model);
        if (!is_internal) { IOObjectRelease(svc); continue; }
        if (!have_id) {
            ok = 0;
            IOObjectRelease(svc);
            continue;
        }
        if (existing) {
            existing->is_apple_fabric =
                existing->is_apple_fabric || is_apple_fabric;
            if (existing->model[0] == '\0' && model[0] != '\0')
                strncpy(existing->model, model,
                        sizeof(existing->model) - 1);
            IOObjectRelease(svc);
            continue;
        }
        if (*count >= PROBE_MAX_SMART_CANDIDATES) {
            ok = 0;
            IOObjectRelease(svc);
            continue;
        }
        SmartCandidate *candidate = &candidates[(*count)++];
        candidate->service = svc; /* ownership transferred */
        candidate->registry_id = registry_id;
        candidate->priority = priority;
        candidate->is_apple_fabric = is_apple_fabric;
        strncpy(candidate->model, model, sizeof(candidate->model) - 1);
        candidate->model[sizeof(candidate->model) - 1] = '\0';
    }
    IOObjectRelease(iter);
    return ok;
}

static int read_nvme_smart_service(io_service_t svc,
                                   ProbeNVMeSMARTData *raw) {
    IOCFPlugInInterface **plug = NULL;
    SInt32 score = 0;
    if (IOCreatePlugInInterfaceForService(
            svc, PROBE_NVME_SMART_USER_CLIENT_TYPE_ID,
            kIOCFPlugInInterfaceID, &plug, &score) != KERN_SUCCESS ||
        !plug)
        return 0;
    int ok = 0;
    ProbeIONVMeSMARTInterface **smart_iface = NULL;
    HRESULT hr = (*plug)->QueryInterface(
        plug, CFUUIDGetUUIDBytes(PROBE_NVME_SMART_INTERFACE_ID),
        (LPVOID *)&smart_iface);
    if (hr == S_OK && smart_iface) {
        memset(raw, 0, sizeof(*raw));
        ok = (*smart_iface)->SMARTReadData(smart_iface, raw) ==
             kIOReturnSuccess;
        (*smart_iface)->Release(smart_iface);
    }
    IODestroyPlugInInterface(plug);
    return ok;
}

static void clear_smart_state(void) {
    smart_available = 0;
    smart_status_ok = smart_critical_warning = -1;
    smart_percentage_used = smart_wear_remaining = -1;
    smart_spare = smart_spare_threshold = -1;
    smart_media_errors = -1;
    smart_written_tb_x100 = smart_read_tb_x100 = -1;
    smart_temp_c_x10 = -1;
    smart_power_cycles = smart_power_on_hours = -1;
    smart_model[0] = '\0';
}

/* NVMe SMART validation rules: spare/threshold/used within 0..100,
 * an all-zero log is a failed read, temperature valid only 273..450 K,
 * data units are 512000 bytes, wear remaining clamps at 0. */
static int fill_smart_state(const ProbeNVMeSMARTData *raw,
                            const char *model) {
    int any_counter = raw->DATA_UNITS_READ[0] || raw->DATA_UNITS_READ[1] ||
        raw->DATA_UNITS_WRITTEN[0] || raw->DATA_UNITS_WRITTEN[1] ||
        raw->POWER_CYCLES[0] || raw->POWER_CYCLES[1] ||
        raw->POWER_ON_HOURS[0] || raw->POWER_ON_HOURS[1] ||
        raw->MEDIA_ERRORS[0] || raw->MEDIA_ERRORS[1];
    int spare = raw->AVAILABLE_SPARE;
    int threshold = raw->AVAILABLE_SPARE_THRESHOLD;
    int used = raw->PERCENTAGE_USED;
    int temp_k = raw->TEMPERATURE;
    if (spare > 100 || threshold > 100 || used > 100) return 0;
    if (!any_counter && !(temp_k > 200 && temp_k < 450) && spare == 0 &&
        threshold == 0 && used == 0)
        return 0;
    clear_smart_state();
    smart_available = 1;
    smart_critical_warning = raw->CRITICAL_WARNING;
    smart_percentage_used = used;
    smart_wear_remaining = used > 100 ? 0 : 100 - used;
    smart_spare = spare;
    smart_spare_threshold = threshold;
    smart_media_errors = raw->MEDIA_ERRORS[1] != 0
        ? INT64_MAX : clamp_i64(raw->MEDIA_ERRORS[0]);
    smart_status_ok = smart_critical_warning == 0 &&
                      smart_media_errors == 0 && spare >= threshold &&
                      used < 100 ? 1 : 0;
    if (model && model[0] != '\0') {
        strncpy(smart_model, model, sizeof(smart_model) - 1);
        smart_model[sizeof(smart_model) - 1] = '\0';
    }
    double read_units = (double)raw->DATA_UNITS_READ[0] +
        (double)raw->DATA_UNITS_READ[1] * 18446744073709551616.0;
    double written_units = (double)raw->DATA_UNITS_WRITTEN[0] +
        (double)raw->DATA_UNITS_WRITTEN[1] * 18446744073709551616.0;
    smart_read_tb_x100 =
        (int64_t)(read_units * 512000.0 / 1e12 * 100.0 + 0.5);
    smart_written_tb_x100 =
        (int64_t)(written_units * 512000.0 / 1e12 * 100.0 + 0.5);
    if (temp_k >= 273 && temp_k < 450) {
        double c = (double)temp_k - 273.15;
        if (c < 0.0) c = 0.0;
        smart_temp_c_x10 = (int64_t)(c * 10.0 + 0.5);
    }
    smart_power_cycles = raw->POWER_CYCLES[1] != 0
        ? INT64_MAX : clamp_i64(raw->POWER_CYCLES[0]);
    smart_power_on_hours = raw->POWER_ON_HOURS[1] != 0
        ? INT64_MAX : clamp_i64(raw->POWER_ON_HOURS[0]);
    return 1;
}

static int smart_refresh_inner(void) {
    clear_smart_state();
    SmartCandidate candidates[PROBE_MAX_SMART_CANDIDATES];
    memset(candidates, 0, sizeof(candidates));
    int candidate_count = 0;
    int ok = 1;
    CFMutableDictionaryRef prop_match = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef matching = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    if (prop_match && matching) {
        CFDictionarySetValue(prop_match, CFSTR("NVMe SMART Capable"),
                             kCFBooleanTrue);
        CFDictionarySetValue(matching, CFSTR(kIOPropertyMatchKey),
                             prop_match);
        CFRelease(prop_match);
        ok = collect_smart_candidates(matching, 0, candidates,
                                      &candidate_count);
    } else {
        if (prop_match) CFRelease(prop_match);
        if (matching) CFRelease(matching);
        ok = 0;
    }
    if (ok)
        ok = collect_smart_candidates(
            IOServiceMatching("IONVMeBlockStorageDevice"), 1,
            candidates, &candidate_count);
    if (ok)
        ok = collect_smart_candidates(
            IOServiceMatching("AppleANS3NVMeController"), 2,
            candidates, &candidate_count);

    int got_smart = 0;
    if (ok && candidate_count > 0) {
        int group[PROBE_MAX_SMART_CANDIDATES];
        for (int i = 0; i < candidate_count; i++) group[i] = i;
        for (int i = 0; i < candidate_count; i++) {
            for (int j = i + 1; j < candidate_count; j++) {
                if (group[i] == group[j]) continue;
                int related = registry_entry_has_ancestor(
                        candidates[i].service,
                        candidates[j].registry_id) ||
                    registry_entry_has_ancestor(
                        candidates[j].service,
                        candidates[i].registry_id);
                if (!related) continue;
                int from = group[j], to = group[i];
                for (int k = 0; k < candidate_count; k++)
                    if (group[k] == from) group[k] = to;
            }
        }
        int group_count = 0, apple_fabric_groups = 0;
        int apple_fabric_group = -1;
        for (int i = 0; i < candidate_count; i++) {
            int first_of_group = 1, group_is_apple_fabric = 0;
            for (int j = 0; j < candidate_count; j++) {
                if (group[j] != group[i]) continue;
                if (j < i) first_of_group = 0;
                if (candidates[j].is_apple_fabric)
                    group_is_apple_fabric = 1;
            }
            if (!first_of_group) continue;
            group_count++;
            if (group_is_apple_fabric) {
                apple_fabric_groups++;
                apple_fabric_group = group[i];
            }
        }
        int selected_group = -1;
        if (group_count == 1) selected_group = group[0];
        else if (apple_fabric_groups == 1)
            selected_group = apple_fabric_group;
        if (selected_group >= 0) {
            const char *group_model = "";
            for (int i = 0; i < candidate_count; i++) {
                if (group[i] == selected_group &&
                    candidates[i].model[0] != '\0') {
                    group_model = candidates[i].model;
                    break;
                }
            }
            for (int i = 0; i < candidate_count && !got_smart; i++) {
                if (group[i] != selected_group) continue;
                ProbeNVMeSMARTData raw;
                if (read_nvme_smart_service(candidates[i].service,
                                            &raw)) {
                    const char *model = candidates[i].model[0] != '\0'
                        ? candidates[i].model : group_model;
                    got_smart = fill_smart_state(&raw, model);
                }
            }
        }
    }
    for (int i = 0; i < candidate_count; i++)
        IOObjectRelease(candidates[i].service);
    if (!got_smart) clear_smart_state();
    return got_smart;
}

#else
static int is_whole_disk(const char *name) {
    size_t len = strlen(name);
    if (strncmp(name, "nvme", 4) == 0) {
        /* nvme0n1 yes, nvme0n1p1 no */
        return strchr(name, 'p') == NULL && len > 6;
    }
    if (strncmp(name, "mmcblk", 6) == 0) return strchr(name, 'p') == NULL;
    if ((strncmp(name, "sd", 2) == 0 || strncmp(name, "vd", 2) == 0 ||
         strncmp(name, "hd", 2) == 0) && len == 3)
        return name[2] >= 'a' && name[2] <= 'z';
    return 0;
}
int64_t probe_disk_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_disk_refresh < 0.4) return disk_available ? 1 : 0;
    last_disk_refresh = now;
    refresh_root_capacity(now);
    FILE *f = fopen("/proc/diskstats", "r");
    if (!f) { disk_available = 0; disk_read = disk_write = -1; return 0; }
    ProbeSample samples[PROBE_MAX_ENTS];
    int n = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        unsigned major = 0, minor = 0;
        char name[64] = "";
        unsigned long long v[11] = {0};
        int got = sscanf(line, "%u %u %63s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
            &major, &minor, name,
            &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6],&v[7],&v[8],&v[9],&v[10]);
        if (got < 10 || !is_whole_disk(name) || n >= PROBE_MAX_ENTS) continue;
        samples[n].id = hash_name(name);
        samples[n].in = v[2] * 512ULL;  /* sectors read */
        samples[n].out = v[6] * 512ULL; /* sectors written */
        n++;
    }
    fclose(f);
    if (n == 0) { disk_available = 0; disk_read = disk_write = -1; return 0; }
    uint64_t si = 0, so = 0;
    counter_update(&disk_state, samples, n, now,
                   &disk_read, &disk_write, &si, &so);
    disk_sess_read = clamp_i64(si);
    disk_sess_write = clamp_i64(so);
    disk_available = 1;
    double done = now_seconds();
    if (done >= now) diag_disk_ms = (int64_t)((done - now) * 1000.0);
    return 1;
}
#endif

int64_t probe_disk_read_bps(void) { return disk_read; }
int64_t probe_disk_write_bps(void) { return disk_write; }
int64_t probe_disk_session_read_bytes(void) { return disk_sess_read; }
int64_t probe_disk_session_write_bytes(void) { return disk_sess_write; }
int64_t probe_root_total_bytes(void) { return root_total; }
int64_t probe_root_used_bytes(void) { return root_used; }
int64_t probe_root_available_bytes(void) { return root_avail; }
int64_t probe_diag_disk_ms(void) { return diag_disk_ms; }

/* SMART changes slowly and enumeration is the expensive part:
 * at most one read per 60 s, cached in between. */
int64_t probe_smart_refresh(void) {
    double now = now_seconds();
    if (now < 0) return 0;
    if (now - last_smart_refresh < 60.0)
        return smart_available ? 1 : 0;
    last_smart_refresh = now;
#if defined(__APPLE__)
    int ok = smart_refresh_inner();
    double done = now_seconds();
    if (done >= now) diag_smart_ms = (int64_t)((done - now) * 1000.0);
    return ok ? 1 : 0;
#else
    diag_smart_ms = 0;
    return 0; /* Linux: SMART unavailable */
#endif
}
int64_t probe_smart_status_ok(void) { return smart_status_ok; }
int64_t probe_smart_critical_warning(void) {
    return smart_critical_warning;
}
int64_t probe_smart_percentage_used(void) {
    return smart_percentage_used;
}
int64_t probe_smart_wear_remaining(void) { return smart_wear_remaining; }
int64_t probe_smart_spare(void) { return smart_spare; }
int64_t probe_smart_spare_threshold(void) {
    return smart_spare_threshold;
}
int64_t probe_smart_media_errors(void) { return smart_media_errors; }
int64_t probe_smart_written_tb_x100(void) {
    return smart_written_tb_x100;
}
int64_t probe_smart_read_tb_x100(void) { return smart_read_tb_x100; }
int64_t probe_smart_temp_c_x10(void) { return smart_temp_c_x10; }
int64_t probe_smart_power_cycles(void) { return smart_power_cycles; }
int64_t probe_smart_power_on_hours(void) {
    return smart_power_on_hours;
}
int64_t probe_diag_smart_ms(void) { return diag_smart_ms; }

const char *probe_smart_model_text(void) { return smart_model; }

void probe_disk_on_wake(void) {
    disk_state.has_baseline = 0;
    disk_state.rebase_next = 1;
    disk_read = disk_write = -1;
    last_disk_refresh = -1000.0;
    last_root_refresh = -1000.0;
    last_smart_refresh = -1000.0;
#if defined(__APPLE__)
    virt_cache_count = 0;
#endif
}
