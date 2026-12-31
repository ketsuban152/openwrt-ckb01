/* SPDX-License-Identifier: GPL-2.0-only */
/* CKB01 NAS NR-SA cell control. No DIAG, NV, reset, WDS or mode changes. */
#include "modem.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef CKB01_CELL_JOURNAL
#define CKB01_CELL_JOURNAL "/tmp/ckb01-cell-last.json"
#endif
#ifndef CKB01_CELL_LOCK
#define CKB01_CELL_LOCK "/var/lock/ckb01-radio.lock"
#endif
#define JOURNAL CKB01_CELL_JOURNAL
#ifndef CKB01_LOCK_OBSERVE_US
#define CKB01_LOCK_OBSERVE_US 90000000
#endif
static const unsigned scs_values[] = {15, 30, 60, 120, 240};
static unsigned u16(const guint8 *p) { return p[0] | (unsigned)p[1] << 8; }
static guint32 u32(const guint8 *p) {
  return u16(p) | (guint32)u16(p + 2) << 16;
}
static guint64 u64(const guint8 *p) {
  return u32(p) | (guint64)u32(p + 4) << 32;
}
static void put32(guint8 *p, guint32 v) {
  for (unsigned i = 0; i < 4; i++)
    p[i] = v >> (8 * i);
}
static void num(json_object *o, const char *k, int64_t n) {
  json_object_object_add(o, k, json_object_new_int64(n));
}
static void flag(json_object *o, const char *k, bool v) {
  json_object_object_add(o, k, json_object_new_boolean(v));
}
static void text(json_object *o, const char *k, const char *v) {
  json_object_object_add(o, k, json_object_new_string(v));
}
static GByteArray *field(json_object *o, const char *k) {
  json_object *t = NULL;
  if (!json_object_object_get_ex(o, "tlvs", &t) || !strlen(jstr(t, k)))
    return NULL;
  return hex_decode(jstr(t, k), NULL);
}
static bool empty_error(json_object *o) {
  return !good(o) && jint(o, "protocol_error") == 3;
}
static json_object *call(Modem *m, QmiMessage *q) {
  GError *e = NULL;
  json_object *r = q ? execute(m, q, false, &e) : NULL;
  if (q)
    qmi_message_unref(q);
  if (!r)
    r = failure(e ? e->message : "cannot create NAS request");
  g_clear_error(&e);
  return r;
}
bool cell_identity(guint8 b[74], unsigned pci, unsigned arfcn, unsigned scs,
                   unsigned band) {
  unsigned i;
  for (i = 0; i < G_N_ELEMENTS(scs_values); i++)
    if (scs_values[i] == scs)
      break;
  if (pci > 1007 || arfcn > 3279165 || !arfcn || !band || band > 512 ||
      i == G_N_ELEMENTS(scs_values))
    return false;
  memset(b, 0, 74);
  b[0] = pci;
  b[1] = pci >> 8;
  put32(b + 2, i);
  put32(b + 6, arfcn);
  b[10 + (band - 1) / 8] |= 1U << ((band - 1) % 8);
  return true;
}
static json_object *identity_decode(const guint8 *b, size_t n) {
  if (n != 74 || u16(b) > 1007 || u32(b + 2) >= G_N_ELEMENTS(scs_values))
    return failure("invalid NR identity");
  json_object *o = json_object_new_object(), *bands = json_object_new_array();
  flag(o, "ok", true);
  num(o, "pci", u16(b));
  num(o, "arfcn", u32(b + 6));
  num(o, "scs_khz", scs_values[u32(b + 2)]);
  for (unsigned i = 0; i < 512; i++)
    if (b[10 + i / 8] & (1U << (i % 8)))
      json_object_array_add(bands, json_object_new_int(i + 1));
  json_object_object_add(o, "bands", bands);
  return o;
}
static json_object *query(Modem *m) {
  json_object *o = call(m, request(m, 3, 0x10f, NULL));
  GByteArray *t = field(o, "10"), *b = field(o, "11");
  text(o, "lock_state", "unknown");
  if (good(o) && t && t->len == 4) {
    unsigned type = u32(t->data);
    num(o, "config_type", type);
    if (type == 0 && b && b->len == 74) {
      text(o, "lock_state", "cell");
      json_object *target = identity_decode(b->data, b->len);
      if (!good(target))
        flag(o, "ok", false);
      json_object_object_add(o, "target", target);
    } else if (type == 1)
      text(o, "lock_state", "frequencies");
    else if (type == 2)
      text(o, "lock_state", "unlocked");
    else {
      flag(o, "ok", false);
      text(o, "error", "malformed NR lock config");
    }
  } else if (good(o)) {
    flag(o, "ok", false);
    text(o, "error", "missing NR lock config type");
  }
  if (empty_error(o))
    text(o, "note",
         "CKB01 empty-config quirk; Internal(3) alone does not prove unlocked");
  if (t)
    g_byte_array_unref(t);
  if (b)
    g_byte_array_unref(b);
  return o;
}
static unsigned rf_band(Modem *m,unsigned iface) {
 json_object *o=call(m,request(m,3,0x31,NULL));GByteArray *b=field(o,"11");unsigned band=0;
 if(good(o)&&b&&b->len>=1&&b->len==1U+7*b->data[0])for(unsigned i=0;i<b->data[0];i++)if(b->data[1+7*i]==iface){const char *name=qmi_nas_active_band_get_string(u16(b->data+2+7*i));if(name){const char *dash=strrchr(name,'-');if(dash)band=strtoul(dash+1,NULL,10);}}
 if(b){g_byte_array_unref(b);}json_object_put(o);return band;
}
static json_object *serving(Modem *m) {
  json_object *o = json_object_new_object(),
              *sys = call(m, request(m, 3, 0x4d, NULL)),
              *c = call(m, request(m, 3, 0x43, NULL));
  GByteArray *sa = field(sys, "4a"), *scs = field(sys, "5d"),
             *freq = field(c, "2e"), *cell = field(c, "2f");
  GByteArray *lte=field(c,"13"),*lte_status=field(sys,"14");
  if(good(sys)&&good(c)&&lte&&lte_status&&lte_status->len==3&&lte_status->data[0]==2){
    json_object *decoded=cell_lte_decode(lte->data,lte->len),*ls=NULL;json_object_object_get_ex(decoded,"serving",&ls);
    if(good(decoded)&&ls){json_object_put(o);o=json_object_get(ls);num(o,"band",rf_band(m,8));flag(o,"nsa",sa&&sa->len==3&&sa->data[0]==2);}
    json_object_put(decoded);json_object_object_add(o,"system_raw",sys);json_object_object_add(o,"cell_raw",c);
    if(sa){g_byte_array_unref(sa);}if(scs){g_byte_array_unref(scs);}if(freq){g_byte_array_unref(freq);}if(cell){g_byte_array_unref(cell);}g_byte_array_unref(lte);g_byte_array_unref(lte_status);return o;
  }
  if(lte){g_byte_array_unref(lte);}if(lte_status){g_byte_array_unref(lte_status);}
  bool ok = good(sys) && good(c) && sa && sa->len == 3 && sa->data[0] == 2 &&
            freq && freq->len == 4 && cell && cell->len == 22;
  flag(o, "ok", ok);
  flag(o, "sa", ok);
  text(o,"rat",ok?"nr":"unknown");
  if (ok) {
    const guint8 *v = cell->data;
    char nci[32], plmn[8];
    snprintf(nci, sizeof(nci), "%llu", (unsigned long long)u64(v + 6));
    /* 3GPP BCD PLMN, preserving two/three MNC digits. */
    unsigned d[] = {v[0] & 15, v[0] >> 4, v[1] & 15,
                    v[2] & 15, v[2] >> 4, v[1] >> 4};
    for (unsigned j = 0; j < 5; j++)
      plmn[j] = d[j] <= 9 ? '0' + d[j] : '?';
    plmn[5] = 0;
    if (d[5] != 15) {
      size_t n = strlen(plmn);
      if (n < sizeof(plmn) - 1) {
        plmn[n] = '0' + d[5];
        plmn[n + 1] = 0;
      }
    }
    num(o,"band",rf_band(m,12));
    text(o, "plmn", plmn);
    text(o, "nci", nci);
    num(o, "pci", u16(v + 14));
    num(o, "arfcn", u32(freq->data));
    num(o, "tac", (unsigned)v[3] << 16 | (unsigned)v[4] << 8 | v[5]);
    num(o, "rsrp",
        (int16_t)u16(v + 18) / 10.0); /* Original tenths remain in raw TLV. */
    if (scs && scs->len == 4 && u32(scs->data) < G_N_ELEMENTS(scs_values))
      num(o, "scs_khz", scs_values[u32(scs->data)]);
  }
  json_object_object_add(o, "system_raw", sys);
  json_object_object_add(o, "cell_raw", c);
  if (sa)
    g_byte_array_unref(sa);
  if (scs)
    g_byte_array_unref(scs);
  if (freq)
    g_byte_array_unref(freq);
  if (cell)
    g_byte_array_unref(cell);
  return o;
}
json_object *cell_serving(Modem *m){return serving(m);}
/* Actual NAS 0x0085 incremental result list (TLV 0x10): u16 count, then
 * MCC u16, MNC u16, status u8, RAT u8, PCS u8, description length u8 and
 * description bytes.  CKB01 returns this list instead of a TLV 0x17 array. */
static const char *scan_rat_name(unsigned rat) {
  switch (rat) {
  case 4:
    return "gsm";
  case 5:
    return "umts";
  case 8:
    return "lte";
  case 9:
    return "tdscdma";
  case 12:
    return "nr";
  default:
    return "unknown";
  }
}
static bool scan_network_seen(json_object *networks, const char *plmn,
                              unsigned rat) {
  for (size_t i = 0; i < json_object_array_length(networks); i++) {
    json_object *n = json_object_array_get_idx(networks, i);
    if (jint(n, "rat") == (int64_t)rat && !strcmp(jstr(n, "plmn"), plmn))
      return true;
  }
  return false;
}
static bool scan_networks_append(json_object *networks, const guint8 *p,
                                 size_t n) {
  if (n < 2)
    return false;
  unsigned count = u16(p);
  size_t i = 2;
  for (unsigned k = 0; k < count; k++) {
    if (n - i < 8)
      return false;
    unsigned mcc = u16(p + i), mnc = u16(p + i + 2), status = p[i + 4],
             rat = p[i + 5], pcs = p[i + 6], len = p[i + 7];
    i += 8;
    if (n - i < len)
      return false;
    char plmn[8], desc[128];
    g_snprintf(plmn, sizeof(plmn), pcs ? "%03u%03u" : "%03u%02u", mcc, mnc);
    unsigned dl = len < sizeof(desc) - 1 ? len : sizeof(desc) - 1;
    for (unsigned j = 0; j < dl; j++) {
      guint8 c = p[i + j];
      desc[j] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    desc[dl] = 0;
    if (!scan_network_seen(networks, plmn, rat)) {
      json_object *o = json_object_new_object();
      num(o, "mcc", mcc);
      num(o, "mnc", mnc);
      num(o, "status", status);
      num(o, "rat", rat);
      text(o, "rat_name", scan_rat_name(rat));
      num(o, "pcs", pcs);
      text(o, "plmn", plmn);
      text(o, "description", desc);
      json_object_array_add(networks, o);
    }
    i += len;
  }
  return i == n;
}
json_object *cell_scan_decode(const guint8 *p, size_t n) {
  json_object *o = json_object_new_object(), *networks = json_object_new_array();
  json_object_object_add(o, "networks", networks);
  if (!scan_networks_append(networks, p, n)) {
    flag(o, "ok", false);
    text(o, "error", "truncated/invalid NR scan network list");
    return o;
  }
  flag(o, "ok", true);
  return o;
}
static json_object *scan_signal_array(const guint8 *p, size_t n) {
  if (!p || n < 1 || n != 1U + 4U * p[0])
    return NULL;
  json_object *a = json_object_new_array();
  for (unsigned i = 0; i < p[0]; i++)
    json_object_array_add(a,
                          json_object_new_int64((int32_t)u32(p + 1 + 4 * i)));
  return a;
}
static bool scan_band_mask(Modem *m, guint8 mask[64], unsigned *band) {
  memset(mask, 0, 64);
  const char *requested = getenv("CKB01_SCAN_NR_BAND");
  unsigned b = requested && *requested ? strtoul(requested, NULL, 10) : 0;
  if (!b)
    b = rf_band(m, 12);
  if (b) {
    if (b > 512)
      return false;
    mask[(b - 1) / 8] |= 1U << ((b - 1) % 8);
    *band = b;
    return true;
  }
  /* Without a serving band (for example limited service or an empty LuCI
   * band field), scan every NR band reported by module capability. */
  json_object *cap = call(m, request(m, 2, 0x45, NULL)), *bands = NULL;
  unsigned count = 0;
  if (good(cap) && json_object_object_get_ex(cap, "nr_bands", &bands) &&
      json_object_is_type(bands, json_type_array)) {
    for (size_t i = 0; i < json_object_array_length(bands); i++) {
      int v = json_object_get_int(json_object_array_get_idx(bands, i));
      if (v > 0 && v <= 512 && !(mask[(v - 1) / 8] & (1U << ((v - 1) % 8)))) {
        mask[(v - 1) / 8] |= 1U << ((v - 1) % 8);
        count++;
      }
    }
  }
  json_object_put(cap);
  *band = 0;
  return count > 0;
}
#define SCAN_IDLE_TIMEOUT_US (30 * G_USEC_PER_SEC)
#define SCAN_MAX_TIME_US (120 * G_USEC_PER_SEC)
#define SCAN_ABORT_GRACE_US (3 * G_USEC_PER_SEC)
typedef struct {
  json_object *networks, *indications, *quality, *strength;
  bool saw_networks, malformed, saw_progress;
  int status;
} ScanCollect;
static void scan_collect_init(ScanCollect *c) {
  memset(c, 0, sizeof(*c));
  c->networks = json_object_new_array();
  c->indications = json_object_new_array();
  c->status = -1;
}
static void scan_collect_free(ScanCollect *c) {
  if (c->networks)
    json_object_put(c->networks);
  if (c->indications)
    json_object_put(c->indications);
  if (c->quality)
    json_object_put(c->quality);
  if (c->strength)
    json_object_put(c->strength);
  memset(c, 0, sizeof(*c));
}
static bool scan_collect(Modem *m, unsigned cid, ScanCollect *c) {
  bool final = false;
  while (!g_queue_is_empty(&m->indications)) {
    QmiMessage *ind = g_queue_pop_head(&m->indications);
    bool match = qmi_message_get_service(ind) == 3 &&
                 qmi_message_get_message_id(ind) == 0x85 &&
                 qmi_message_get_client_id(ind) == cid;
    guint16 n = 0;
    const guint8 *status = match ? qmi_message_get_raw_tlv(ind, 1, &n) : NULL;
    if (status && n == 4) {
      unsigned state = u32(status);
      c->status = (int)state;
      c->saw_progress = true;
      json_object *dec = decode_message(ind, NULL);
      if (dec)
        json_object_array_add(c->indications, dec);
      const guint8 *v = qmi_message_get_raw_tlv(ind, 0x10, &n);
      if (v) {
        if (scan_networks_append(c->networks, v, n))
          c->saw_networks = true;
        else
          c->malformed = true;
      }
      v = qmi_message_get_raw_tlv(ind, 0x13, &n);
      if (v) {
        json_object *a = scan_signal_array(v, n);
        if (a) {
          if (c->quality)
            json_object_put(c->quality);
          c->quality = a;
        }
      }
      v = qmi_message_get_raw_tlv(ind, 0x14, &n);
      if (v) {
        json_object *a = scan_signal_array(v, n);
        if (a) {
          if (c->strength)
            json_object_put(c->strength);
          c->strength = a;
        }
      }
      if (state != 1) /* 1 is partial; accumulate until a final status */
        final = true;
    }
    qmi_message_unref(ind);
  }
  return final;
}
static json_object *scan_result(ScanCollect *c, json_object *response,
                                json_object *abort, unsigned band, bool complete,
                                const char *error) {
  json_object *out = complete ? json_object_new_object() : failure(error);
  if (complete)
    flag(out, "ok", true);
  json_object_object_add(out, "cells", json_object_new_array());
  json_object *networks = c->networks;
  c->networks = NULL;
  json_object_object_add(out, "networks", networks);
  if (c->quality) {
    json_object_object_add(out, "signal_quality", c->quality);
    c->quality = NULL;
  }
  if (c->strength) {
    json_object_object_add(out, "signal_strength", c->strength);
    c->strength = NULL;
    text(out, "signal_strength_unit", "unknown");
  }
  if (c->status >= 0)
    num(out, "scan_status", c->status);
  num(out, "band_scope", band);
  json_object_object_add(out, "response", response);
  if (abort)
    json_object_object_add(out, "abort", abort);
  json_object_object_add(out, "indications", c->indications);
  c->indications = NULL;
  return out;
}
static json_object *scan(Modem *m) {
  QmiMessage *q = request(m, 3, 0x85, NULL);
  if (!q)
    return failure("NAS unavailable");
  guint8 mask[64];
  unsigned band = 0;
  if (!scan_band_mask(m, mask, &band)) {
    qmi_message_unref(q);
    return failure("NR band unavailable");
  }
  add8(q, 0x10, 0x10); /* NR5G */
  add32(q, 0x11, 0);   /* PLMN scan; scan type 5 is not in the NAS IDL */
  add8(q, 0x19, 1);    /* incremental network results */
  qmi_message_add_raw_tlv(q, 0x1c, mask, 64, NULL);
  unsigned cid = qmi_message_get_client_id(q);
  json_object *r = call(m, q);
  if (!good(r))
    return r;
  ScanCollect c;
  scan_collect_init(&c);
  gint64 started = g_get_monotonic_time(), last_progress = started;
  bool got_final = false;
  const char *error = NULL;
  for (;;) {
    while (g_main_context_iteration(NULL, false)) {
    }
    bool final = scan_collect(m, cid, &c);
    gint64 now = g_get_monotonic_time();
    if (c.saw_progress) {
      c.saw_progress = false;
      last_progress = now;
    }
    if (final) {
      got_final = true;
      if (c.status == 0 && c.saw_networks && !c.malformed)
        break;
      error = c.status == 0
                  ? (c.saw_networks ? "truncated/invalid NR scan network list"
                                    : "NR scan completed without network list")
                  : "NR scan incomplete or aborted";
      break;
    }
    if (modem_stopping) {
      error = "scan cancelled by request";
      break;
    }
    if (now - last_progress >= SCAN_IDLE_TIMEOUT_US) {
      error = "scan stopped: no progress before timeout; partial results included";
      break;
    }
    if (now - started >= SCAN_MAX_TIME_US) {
      error = "scan stopped at safety limit; partial results included";
      break;
    }
    g_usleep(20000);
  }
  if (got_final && c.status == 0 && c.saw_networks && !c.malformed) {
    json_object *out = scan_result(&c, r, NULL, band, true, NULL);
    scan_collect_free(&c);
    return out;
  }
  if (got_final) {
    json_object *out = scan_result(&c, r, NULL, band, false, error);
    scan_collect_free(&c);
    return out;
  }
  bool cancelled = modem_stopping;
  bool was_shutting_down = m->shutting_down;
  m->shutting_down = was_shutting_down || modem_stopping;
  if (modem_stopping)
    g_cancellable_reset(m->cancel);
  json_object *abort = call(m, request(m, 3, 0xc2, NULL));
  m->shutting_down = was_shutting_down;
  gint64 grace_until = g_get_monotonic_time() + SCAN_ABORT_GRACE_US;
  bool final_after_abort = false;
  while (g_get_monotonic_time() < grace_until) {
    while (g_main_context_iteration(NULL, false)) {
    }
    if (scan_collect(m, cid, &c)) {
      final_after_abort = true;
      break;
    }
    g_usleep(20000);
  }
  if (!cancelled && !modem_stopping && c.status == 0 && c.saw_networks &&
      !c.malformed) {
    json_object *out = scan_result(&c, r, abort, band, true, NULL);
    scan_collect_free(&c);
    return out;
  }
  if (cancelled || modem_stopping)
    error = "scan cancelled by request; partial results included";
  else if (final_after_abort && c.status == 0)
    error = c.saw_networks ? "truncated/invalid NR scan network list"
                           : "NR scan completed without network list";
  else if (final_after_abort)
    error = "scan incomplete or aborted; partial results included";
  json_object *out = scan_result(&c, r, abort, band, false, error);
  scan_collect_free(&c);
  return out;
}
static char *boot_id(void) {
  char *s = NULL;
  if (!g_file_get_contents("/proc/sys/kernel/random/boot_id", &s, NULL, NULL))
    return g_strdup("unknown");
  return g_strstrip(s);
}
static bool write_journal(const char *path, json_object *o) {
  char *next=g_strconcat(path,".next",NULL);
  int fd=open(next,O_WRONLY|O_CREAT|O_TRUNC,0600);
  if(fd<0){g_free(next);return false;}
  const char *raw=json_object_to_json_string_ext(o,JSON_C_TO_STRING_PRETTY);
  size_t n=strlen(raw),off=0;
  while(off<n){ssize_t k=write(fd,raw+off,n-off);if(k<=0)break;off+=k;}
  bool ok=off==n&&fsync(fd)==0;close(fd);
  if(ok)ok=rename(next,path)==0;
  if(!ok)unlink(next);
  if(ok){char *dir=g_path_get_dirname(path);fd=open(dir,O_DIRECTORY|O_RDONLY);if(fd>=0){fsync(fd);close(fd);}g_free(dir);}
  g_free(next);return ok;
}
static bool journal(json_object *o) {
  char *id=boot_id();text(o,"host_boot_id",id);g_free(id);
  num(o,"monotonic_ms",g_get_monotonic_time()/1000);
  bool ok=write_journal(JOURNAL,o);
  const char *durable=getenv("CKB01_CELL_RECOVERY_FILE");
  if(durable&&*durable)ok=write_journal(durable,o)&&ok;
  return ok;
}
bool cell_write_journal(json_object *o){return journal(o);}
static json_object *set(Modem *m, unsigned type, const guint8 *b) {
  QmiMessage *q = request(m, 3, 0x10e, NULL);
  if (!q)
    return failure("NAS unavailable");
  add32(q, 1, type);
  if (type == 0)
    qmi_message_add_raw_tlv(q, 0x10, b, 74, NULL);
  return call(m, q);
}
static json_object *clear(Modem *m) {
  json_object *o = set(m, 2, NULL), *q = query(m);
  bool accepted = good(o);
  text(o, "operation", "clear");
  flag(o, "clear_accepted", accepted);
  json_object_object_add(o, "readback", q);
  if (good(o))
    text(o, "lock_state",
         empty_error(q) ? "cleared_by_ack_empty_query" : "clear_accepted");
  if (accepted && ((good(q) && jint(q, "config_type") != 2) ||
                   (!good(q) && !empty_error(q)))) {
    flag(o, "ok", false);
    text(o, "lock_state", "clear_readback_unverified");
  }
  journal(o);
  return o;
}
static json_object *restore_scan_lock(Modem *m, const guint8 identity[74],
                                      json_object *original_serving) {
  bool was_shutting_down = m->shutting_down;
  m->shutting_down = was_shutting_down || modem_stopping;
  g_cancellable_reset(m->cancel);
  json_object *o = json_object_new_object();
  json_object *ack = set(m, 0, identity), *back = query(m);
  GByteArray *got = field(back, "11");
  bool exact = good(ack) && good(back) && jint(back, "config_type") == 0 &&
               got && got->len == 74 && !memcmp(got->data, identity, 74);
  if (got)
    g_byte_array_unref(got);
  json_object_object_add(o, "response", ack);
  json_object_object_add(o, "readback", back);
  flag(o, "configuration_matches", exact);
  unsigned consecutive = 0;
  json_object *now = NULL;
  gint64 until = g_get_monotonic_time() + 60000000;
  /* Cleanup has its own fresh cancellable and a 60-second bounded grace.
   * SIGTERM cancels the scan, not verification of the restored lock. */
  while (exact && g_get_monotonic_time() < until) {
    if (now)
      json_object_put(now);
    now = serving(m);
    bool same = good(now) && jint(now, "pci") == u16(identity) &&
                jint(now, "arfcn") == u32(identity + 6) &&
                jint(now, "scs_khz") == scs_values[u32(identity + 2)] &&
                (!strlen(jstr(original_serving, "plmn")) ||
                 !strcmp(jstr(now, "plmn"), jstr(original_serving, "plmn")));
    consecutive = same ? consecutive + 1 : 0;
    if (consecutive >= 3)
      break;
    g_usleep(2000000);
  }
  flag(o, "serving_matches", consecutive >= 3);
  flag(o, "ok", exact && consecutive >= 3);
  if (now)
    json_object_object_add(o, "serving", now);
  m->shutting_down = was_shutting_down;
  return o;
}
static json_object *scan_preserving_lock(Modem *m) {
  json_object *before = query(m), *s = serving(m);
  GByteArray *saved = field(before, "11");
  bool active = good(before) && jint(before, "config_type") == 0 && saved &&
                saved->len == 74;
  bool temporarily_released = false;
  json_object *progress = json_object_new_object(), *out = NULL;
  text(progress, "operation", "scan");
  flag(progress, "ok", false);
  flag(progress, "restoration_pending", active);
  json_object_object_add(progress, "before", json_object_get(before));
  json_object_object_add(progress, "serving_before", json_object_get(s));
  text(progress, "phase", active ? "temporarily_unlocking" : "scanning");
  /* A durable journal is required when the management service requests it. */
  if(!journal(progress)) {
    if(saved)g_byte_array_unref(saved);
    json_object_put(before);json_object_put(s);json_object_put(progress);
    return failure("cannot save original lock before scanning; no RF change made");
  }
  if ((!good(before) && !empty_error(before)) ||
      (good(before) && !active && jint(before, "config_type") != 2)) {
    out = failure("cannot preserve unknown/frequency lock; scan not started");
  } else {
    bool ready = true;
    if (active) {
      json_object *unlock = set(m, 2, NULL), *check = query(m);
      ready =
          good(unlock) && (empty_error(check) ||
                           (good(check) && jint(check, "config_type") == 2));
      temporarily_released = ready;
      json_object_object_add(progress, "temporary_clear", unlock);
      json_object_object_add(progress, "temporary_clear_readback", check);
    }
    if (ready && !modem_stopping) {
      text(progress, "phase", "scanning");
      journal(progress);
      out = scan(m);
    } else
      out = failure("temporary unlock failed/cancelled; scan not started");
    bool scan_ok = good(out);
    flag(out, "scan_completed", scan_ok);
    if (active) {
      text(progress, "phase", "restoring_lock");
      journal(progress);
      json_object *restored = restore_scan_lock(m, saved->data, s);
      bool restore_ok = good(restored);
      json_object_object_add(out, "restore", restored);
      flag(out, "restoration_pending", !restore_ok);
      flag(out, "ok", scan_ok && restore_ok);
      if (!restore_ok)
        text(out, "error",
             "scan finished but original lock restoration was not fully "
             "verified");
    }
  }
  text(out, "operation", "scan");
  text(out, "phase", good(out) ? "complete" : "failed");
  flag(out, "lock_temporarily_released", temporarily_released);
  json_object_object_add(out, "baseline", progress);
  journal(out);
  if (saved)
    g_byte_array_unref(saved);
  json_object_put(before);
  json_object_put(s);
  return out;
}
static bool number(const char *s, unsigned *n) {
  if (!s || !*s || *s < '0' || *s > '9')
    return false;
  errno = 0;
  char *e = NULL;
  unsigned long v = strtoul(s, &e, 10);
  if (errno || *e || v > 0xffffffffUL)
    return false;
  *n = v;
  return true;
}
static json_object *recover(Modem *m, const char *path) {
  json_object *o=json_object_from_file(path), *base=o, *before=NULL, *serv=NULL;
  char *id=boot_id();bool same=o&&strcmp(id,"unknown")&& !strcmp(id,jstr(o,"host_boot_id"));g_free(id);
  if(!o||!same||!jint(o,"restoration_pending")) {if(o)json_object_put(o);return failure("no pending recovery for this boot; locks are never replayed across reboot");}
  json_object_object_get_ex(o,"baseline",&base);if(!base)base=o;
  if(!strcmp(jstr(base,"rat"),"lte")||!strcmp(jstr(o,"rat"),"lte")){json_object *r=cell_lte_recover(m,base);flag(r,"restoration_pending",!good(r));text(r,"rat","lte");text(r,"operation","recover");if(!good(r))json_object_object_add(r,"baseline",json_object_get(base));journal(r);json_object_put(o);return r;}
  json_object_object_get_ex(base,"before",&before);json_object_object_get_ex(base,"serving_before",&serv);
  GByteArray *raw=field(before,"11");json_object *decoded=raw?identity_decode(raw->data,raw->len):NULL,*bands=NULL;
  bool valid=good(before)&&jint(before,"config_type")==0&&raw&&raw->len==74&&good(decoded)&&
    json_object_object_get_ex(decoded,"bands",&bands)&&json_object_array_length(bands)==1;
  if(decoded)json_object_put(decoded);
  json_object *r=valid?restore_scan_lock(m,raw->data,serv):
    (empty_error(before)||(good(before)&&jint(before,"config_type")==2))?clear(m):failure("saved recovery is not a validated NR identity or measured empty baseline");
  if(raw)g_byte_array_unref(raw);
  flag(r,"restoration_pending",!good(r));text(r,"operation","recover");
  if(!good(r))json_object_object_add(r,"baseline",json_object_get(base));
  journal(r);json_object_put(o);return r;
}
json_object *cell_control(Modem *m, int argc, char **argv) {
  if(argc&&strcmp(argv[0],"status")&&access("/var/lock/ckb01-radio-policy.lock",F_OK)==0){
    int guard=modem_radio_lock("/var/lock/ckb01-radio-policy.lock",0);if(guard<0)return failure("Radio configuration is running");close(guard);
  }
  if(argc>0&&g_str_has_prefix(argv[0],"lte-"))return cell_lte_control(m,argc,argv);
  if(argc==2&&!strcmp(argv[0],"recover")) {
    int fd=modem_radio_lock(CKB01_CELL_LOCK,0);
    if(fd<0)return failure("radio operation already running");
    json_object *r=recover(m,argv[1]);close(fd);return r;
  }
  if (argc == 1 && !strcmp(argv[0], "status")) {
    json_object *o = json_object_new_object();
    flag(o, "ok", true);
    json_object *s=serving(m);text(o,"rat",jstr(s,"rat"));json_object_object_add(o,"serving",s);
    json_object_object_add(o,"lock",!strcmp(jstr(s,"rat"),"lte")?cell_lte_query(m):query(m));
    json_object *last = json_object_from_file(JOURNAL);
    if (last)
      json_object_object_add(o, "last_operation", last);
    return o;
  }
  bool islock = argc == 5 && !strcmp(argv[0], "lock"),
       isclear = argc == 1 && !strcmp(argv[0], "clear"),
       isscan = argc == 1 && !strcmp(argv[0], "scan");
  unsigned pci = 0, freq = 0, scs = 0, band = 0;
  guint8 b[74];
  if ((!islock && !isclear && !isscan) ||
      (islock && (!number(argv[1], &pci) || !number(argv[2], &freq) ||
                  !number(argv[3], &scs) || !number(argv[4], &band) ||
                  !cell_identity(b, pci, freq, scs, band))))
    return failure("usage: cell status|scan|clear|lock PCI ARFCN SCS_KHZ BAND");
  int fd = modem_radio_lock(CKB01_CELL_LOCK, 0);
  if (fd < 0) {
    return failure("radio operation already running");
  }
  json_object *o = NULL;
  if (isclear)
    o = clear(m);
  else if (isscan)
    o = scan_preserving_lock(m);
  else {
    json_object *before = query(m), *s = serving(m);
    /* Hardware-proven empty-config quirk. Preserve unknown baseline explicitly;
     * never turn an arbitrary Internal response into an unlocked status. */
    if (!good(s) || !jint(s,"sa") || (!good(before) && !empty_error(before)))
      o = failure("need SA service and a readable baseline or the measured "
                  "Internal(3) empty-query response");
    else if (good(before) && jint(before, "config_type") != 0 &&
             jint(before, "config_type") != 2)
      o = failure("clear the existing frequency/unknown lock before using "
                  "single-cell mode");
    else if (band<256 && scs != 15 && scs != 30)
      o = failure("Invalid FR1 SCS (15/30 kHz); no SET sent");
    else if (band==41 && (freq < 499200 || freq > 537999 || (freq - 499200) % 3))
      o = failure("NR-ARFCN is outside the n41 raster");
    else {
      json_object *cap = call(m, request(m, 2, 0x45, NULL)), *bands = NULL;
      bool supported = false;
      if (good(cap) && json_object_object_get_ex(cap, "nr_bands", &bands))
        for (size_t i = 0; i < json_object_array_length(bands); i++)
          if (json_object_get_int(json_object_array_get_idx(bands, i)) ==
              (int)band)
            supported = true;
      json_object_put(cap);
      if (!supported)
        o = failure("target NR band not reported by module");
      else {
        o = json_object_new_object();
        flag(o, "ok", false);
        text(o, "operation", "lock");
        flag(o, "baseline_readable", good(before));
        text(o, "phase", "set");
        json_object_object_add(o, "before", json_object_get(before));
        json_object_object_add(o, "serving_before", json_object_get(s));
        json_object_object_add(o, "target", identity_decode(b, 74));
        flag(o,"restoration_pending",true);
        if(!journal(o)){text(o,"error","cannot persist baseline; no SET sent");goto lock_done;}
        json_object *ack = set(m, 0, b), *back = query(m);
        json_object_object_add(o, "response", ack);
        json_object_object_add(o, "readback", back);
        GByteArray *got = field(back, "11");
        bool exact = good(ack) && good(back) &&
                     jint(back, "config_type") == 0 && got && got->len == 74 &&
                     !memcmp(got->data, b, 74);
        if (got)
          g_byte_array_unref(got);
        flag(o, "readback_matches", exact);
        text(o, "phase", "observe");
        journal(o);
        unsigned consecutive = 0;
        json_object *now = NULL;
        gint64 until = g_get_monotonic_time() + CKB01_LOCK_OBSERVE_US;
        while (exact && !modem_stopping && g_get_monotonic_time() < until) {
          if (now)
            json_object_put(now);
          now = serving(m);
          bool same = good(now) && jint(now,"sa") && jint(now,"band")==band && jint(now, "pci") == pci &&
                      jint(now, "arfcn") == freq &&
                      jint(now, "scs_khz") == scs &&
                      !strcmp(jstr(now, "plmn"), jstr(s, "plmn")) &&
                      (!getenv("CKB01_EXPECTED_NCI") || !strcmp(jstr(now,"nci"),getenv("CKB01_EXPECTED_NCI")));
          consecutive = same ? consecutive + 1 : 0;
          if (consecutive >= 3)
            break;
          g_usleep(2000000);
        }
        bool success = exact && consecutive >= 3 && !modem_stopping;
        flag(o, "ok", success);
        flag(o, "serving_matches", success);
        text(o, "phase", success ? "locked" : "rollback");
        if (now)
          json_object_object_add(o, "serving", now);
        if (!success) {
          /* Signals cancel normal work; cleanup must get a fresh cancellable.
           */
          m->shutting_down = true;
          g_cancellable_reset(m->cancel);
          json_object *rollback = NULL;
          GByteArray *old = field(before, "11");
          if (good(before) && jint(before, "config_type") == 0 && old &&
              old->len == 74)
            rollback = restore_scan_lock(m, old->data, s);
          else if (empty_error(before) || jint(before, "config_type") == 2)
            rollback = clear(m);
          else
            rollback =
                failure("prior configuration cannot be restored automatically");
          if (old)
            g_byte_array_unref(old);
          flag(o,"restoration_pending",!good(rollback));
          json_object_object_add(o, "rollback", rollback);
          text(o, "error",
               "lock not verified; inspect response/readback/rollback before "
               "retry");
        }
        if(success)flag(o,"restoration_pending",false);
        journal(o);
      }
    }
lock_done:
    json_object_put(before);
    json_object_put(s);
  }
  close(fd);
  return o;
}
