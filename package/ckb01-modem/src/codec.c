/* SPDX-License-Identifier: GPL-2.0-only */
#include "modem.h"
#include <string.h>
static guint16 le16(const guint8 *p) { return p[0] | p[1] << 8; }
static guint32 le32(const guint8 *p) {
  return (guint32)le16(p) | (guint32)le16(p + 2) << 16;
}
char *hex_encode(const void *v, size_t n) {
  const guint8 *p = v;
  char *s = g_malloc(n * 2 + 1);
  for (size_t i = 0; i < n; i++)
    g_snprintf(s + 2 * i, 3, "%02x", p[i]);
  s[2 * n] = 0;
  return s;
}
GByteArray *hex_decode(const char *s, GError **e) {
  size_t n = strlen(s);
  if (n % 2 || n > 131070) {
    g_set_error_literal(e, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                        "invalid hex length");
    return NULL;
  }
  GByteArray *b = g_byte_array_sized_new(n / 2);
  for (size_t i = 0; i < n; i += 2) {
    int a = g_ascii_xdigit_value(s[i]), c = g_ascii_xdigit_value(s[i + 1]);
    if (a < 0 || c < 0) {
      g_byte_array_unref(b);
      g_set_error_literal(e, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                          "non-hex input");
      return NULL;
    }
    guint8 x = a * 16 + c;
    g_byte_array_append(b, &x, 1);
  }
  return b;
}
void air_text(json_object *, const char *, const char *);
void air_num(json_object *, const char *, int64_t);
void air_bool(json_object *, const char *, gboolean);
json_object *air_ok(void) {
  json_object *o = json_object_new_object();
  air_bool(o, "ok", TRUE);
  return o;
}
void air_text(json_object *o, const char *k, const char *v) {
  json_object_object_add(o, k, json_object_new_string(v ? v : ""));
}
void air_num(json_object *o, const char *k, int64_t n) {
  json_object_object_add(o, k, json_object_new_int64(n));
}
void air_bool(json_object *o, const char *k, gboolean b) {
  json_object_object_add(o, k, json_object_new_boolean(b));
}
const char *air_str(json_object *o, const char *k) {
  json_object *v = NULL;
  return o && json_object_object_get_ex(o, k, &v) && v
             ? json_object_get_string(v)
             : "";
}
int64_t air_int(json_object *o, const char *k) {
  json_object *v = NULL;
  return o && json_object_object_get_ex(o, k, &v) ? json_object_get_int64(v)
                                                  : 0;
}
json_object *air_error(const char *code, const char *msg) {
  json_object *o = json_object_new_object();
  air_bool(o, "ok", FALSE);
  air_text(o, "code", code);
  air_text(o, "error", msg);
  return o;
}
GByteArray *air_unhex(const char *s) {
  return s ? hex_decode(s, NULL) : NULL;
}
char *air_hex(const void *p, size_t n) { return hex_encode(p, n); }
json_object *failure(const char *s) {
  json_object *o = json_object_new_object();
  json_object_object_add(o, "ok", json_object_new_boolean(false));
  json_object_object_add(o, "error", json_object_new_string(s));
  return o;
}
bool good(json_object *o) {
  json_object *v = NULL;
  return o && json_object_object_get_ex(o, "ok", &v) &&
         json_object_get_boolean(v);
}
const char *jstr(json_object *o, const char *key) {
  json_object *v = NULL;
  return o && json_object_object_get_ex(o, key, &v) ? json_object_get_string(v)
                                                    : "";
}
int64_t jint(json_object *o, const char *key) {
  json_object *v = NULL;
  return o && json_object_object_get_ex(o, key, &v) ? json_object_get_int64(v)
                                                    : -1;
}
static void text_field(json_object *o, const char *key, const guint8 *v,
                       size_t n) {
  char *s = g_strndup((const char *)v, n);
  json_object_object_add(o, key, json_object_new_string(s));
  g_free(s);
}
static void bands(json_object *o, const char *key, const guint8 *v, size_t n,
                  bool list) {
  json_object *a = json_object_new_array();
  if (list) {
    for (unsigned i = 0; i < le16(v); i++)
      json_object_array_add(a, json_object_new_int(le16(v + 2 + i * 2)));
  } else
    for (size_t i = 0; i < n * 8; i++)
      if (v[i / 8] & (1 << (i % 8)))
        json_object_array_add(a, json_object_new_int(i + 1));
  json_object_object_add(o, key, a);
}
json_object *decode_body(unsigned service, const guint8 *p, size_t n,
                         GError **error) {
  json_object *o = NULL, *tlvs = NULL;
  bool result = false;
  const char *why = "truncated QMI body";
  if (n < 7 || le16(p + 5) != n - 7 || (p[0] != 2 && p[0] != 4))
    goto bad;
  unsigned msg = le16(p + 3);
  bool ind = p[0] == 4;
  o = json_object_new_object();
  tlvs = json_object_new_object();
  json_object_object_add(o, "tlvs", tlvs);
  json_object_object_add(o, "service", json_object_new_int(service));
  json_object_object_add(o, "message", json_object_new_int(msg));
  json_object_object_add(o, "transaction", json_object_new_int(le16(p + 1)));
  json_object_object_add(
      o, "kind", json_object_new_string(ind ? "indication" : "response"));
  char *hex = hex_encode(p, n);
  json_object_object_add(o, "raw", json_object_new_string(hex));
  g_free(hex);
  for (size_t i = 7; i < n;) {
    if (n - i < 3)
      goto bad;
    unsigned t = p[i];
    size_t len = le16(p + i + 1);
    i += 3;
    if (len > n - i)
      goto bad;
    const guint8 *v = p + i;
    i += len;
    char key[4];
    g_snprintf(key, sizeof(key), "%02x", t);
    hex = hex_encode(v, len);
    json_object_object_add(tlvs, key, json_object_new_string(hex));
    g_free(hex);
    if (ind && service == 3 && msg == 0x85 && t == 1) {
      if (len != 4) {
        why = "invalid NAS scan status";
        goto bad;
      }
      result = true;
      json_object_object_add(o, "scan_status", json_object_new_int64(le32(v)));
      json_object_object_add(o, "ok", json_object_new_boolean(le32(v) == 0));
    }
    if ((!ind && t == 2) || (ind && service == 36 && t == 1)) {
      if (len != (!ind ? 4U : 2U)) {
        why = "invalid result TLV";
        goto bad;
      }
      unsigned code = !ind ? le16(v + 2) : le16(v);
      bool ok = !ind ? le16(v) == 0 : code == 0;
      result = true;
      json_object_object_add(o, "ok", json_object_new_boolean(ok));
      json_object_object_add(o, "protocol_error", json_object_new_int(code));
    }
    if (service == 2 && msg == 0x45) {
      if (t == 0x10)
        bands(o, "lte_mask_bands", v, len, false);
      if (t == 0x12 || t == 0x13) {
        if (len < 2 || len != 2U + le16(v) * 2U) {
          why = "invalid band array";
          goto bad;
        }
        bands(o, t == 0x12 ? "lte_bands" : "nr_bands", v, len, true);
      }
    }
    if (service == 2 && msg == 0x23 && t == 1)
      text_field(o, "revision", v, len);
    if (service == 36 && ind) {
      if (t == 0x10) {
        if (len != 4)
          goto bad;
        json_object_object_add(o, "token", json_object_new_int64(le32(v)));
      }
      if (msg == 0x22 && (t == 0x11 || t == 0x12)) {
        if (len < 1 || len != 1U + v[0])
          goto bad;
        hex = hex_encode(v + 1, len - 1);
        json_object_object_add(o, t == 0x11 ? "active_id" : "pending_id",
                               json_object_new_string(hex));
        g_free(hex);
      }
      if (msg == 0x28 && t == 0x12) {
        if (len < 1 || len != 1U + v[0])
          goto bad;
        text_field(o, "description", v + 1, len - 1);
      }
      if (msg == 0x28 && (t == 0x11 || t == 0x13)) {
        if (len != 4)
          goto bad;
        json_object_object_add(o, t == 0x11 ? "size" : "version",
                               json_object_new_int64(le32(v)));
      }
    }
    if (service == 26 && t == 0x10) {
      if (len != 1)
        goto bad;
      json_object_object_add(o, "qos_header", json_object_new_int(v[0]));
    }
    if (service == 26 && t >= 0x11 && t <= 0x13) {
      if (len != 4)
        goto bad;
      json_object_object_add(o,
                             t == 0x11   ? "link_layer"
                             : t == 0x12 ? "uplink_aggregation"
                                         : "downlink_aggregation",
                             json_object_new_int64(le32(v)));
    }
    if (service == 26 && (msg == 0x20 || msg == 0x21) &&
        (t == 0x15 || t == 0x16)) {
      if (len != 4)
        goto bad;
      json_object_object_add(o,
                             t == 0x15 ? "downlink_max_datagrams"
                                       : "downlink_max_size",
                             json_object_new_int64(le32(v)));
    }
  }
  if (!result) {
    why = "missing operation result";
    goto bad;
  }
  return o;
bad:
  if (o)
    json_object_put(o);
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, why);
  return NULL;
}
json_object *decode_message(QmiMessage *m, GError **error) {
  gsize n = 0;
  const guint8 *p = qmi_message_get_raw(m, &n, error);
  if (!p || n < 6)
    return NULL;
  json_object *o = decode_body(qmi_message_get_service(m), p + 6, n - 6, error);
  if (o) {
    char *decoded = qmi_message_get_printable_full(m, NULL, "");
    json_object_object_add(o, "decoded",
                           json_object_new_string(decoded ? decoded : ""));
    g_free(decoded);
  }
  return o;
}
void add32(QmiMessage *m, guint8 t, guint32 x) {
  x = GUINT32_TO_LE(x);
  qmi_message_add_raw_tlv(m, t, (guint8 *)&x, 4, NULL);
}
void add16(QmiMessage *m, guint8 t, guint16 x) {
  x = GUINT16_TO_LE(x);
  qmi_message_add_raw_tlv(m, t, (guint8 *)&x, 2, NULL);
}
void add8(QmiMessage *m, guint8 t, guint8 x) {
  qmi_message_add_raw_tlv(m, t, &x, 1, NULL);
}
void addhex(QmiMessage *m, guint8 t, const char *s) {
  GByteArray *b = hex_decode(s, NULL);
  if (b) {
    qmi_message_add_raw_tlv(m, t, b->data, b->len, NULL);
    g_byte_array_unref(b);
  }
}
static const char *card_state_name(unsigned s) {
  switch (s) {
  case 0: return "absent";
  case 1: return "present";
  case 2: return "error";
  default: return "unknown";
  }
}
static const char *app_state_name(unsigned s) {
  switch (s) {
  case 0: return "unknown";
  case 1: return "detected";
  case 2: return "pin_required";
  case 3: return "puk_required";
  case 4: return "check_personalization";
  case 5: return "pin1_blocked";
  case 6: return "illegal";
  case 7: return "ready";
  default: return "unknown";
  }
}
json_object *sim_card_status_decode(const char *hex) {
  GByteArray *b = hex_decode(hex, NULL);
  json_object *o = NULL;
  if (!b)
    return air_error("INVALID_SIM", "Malformed SIM card status");
  const guint8 *v = b->data;
  size_t n = b->len, off = 9;
  if (n < 9)
    goto bad;
  o = air_ok();
  unsigned g = le16(v);
  air_num(o, "active_slot", g == 0xffff ? 0 : ((g >> 8) + 1));
  air_num(o, "active_app", g == 0xffff ? 0 : (g & 0xff) + 1);
  unsigned nc = v[8];
  json_object *cards = json_object_new_array();
  json_object_object_add(o, "cards", cards);
  for (unsigned i = 0; i < nc; i++) {
    if (off + 6 > n)
      goto bad;
    json_object *c = json_object_new_object();
    air_num(c, "slot", i + 1);
    air_num(c, "state", v[off]);
    air_text(c, "state_name", card_state_name(v[off]));
    air_num(c, "error", v[off + 4]);
    unsigned na = v[off + 5];
    off += 6;
    json_object *apps = json_object_new_array();
    json_object_object_add(c, "apps", apps);
    for (unsigned j = 0; j < na; j++) {
      if (off + 7 > n) {
        json_object_put(c);
        goto bad;
      }
      unsigned type = v[off], st = v[off + 1], ps = v[off + 2],
               pf = v[off + 3], al = v[off + 6];
      if (off + 7 + al + 7 > n) {
        json_object_put(c);
        goto bad;
      }
      json_object *a = json_object_new_object();
      air_num(a, "index", j + 1);
      air_num(a, "type", type);
      air_num(a, "state", st);
      air_text(a, "state_name", app_state_name(st));
      air_num(a, "perso_state", ps);
      air_num(a, "perso_feature", pf);
      air_num(a, "aid_len", al);
      char *aid = hex_encode(v + off + 7, al);
      air_text(a, "aid", aid);
      g_free(aid);
      air_num(a, "pin1_state", v[off + 7 + al + 1]);
      air_num(a, "pin2_state", v[off + 7 + al + 4]);
      json_object_array_add(apps, a);
      off += 7 + al + 7;
    }
    json_object_array_add(cards, c);
  }
  g_byte_array_unref(b);
  return o;
bad:
  if (o)
    json_object_put(o);
  g_byte_array_unref(b);
  return air_error("INVALID_SIM", "Malformed SIM card status");
}
json_object *sim_slot_status_decode(const char *hex) {
  GByteArray *b = hex_decode(hex, NULL);
  json_object *o = NULL;
  if (!b)
    return air_error("INVALID_SLOT", "Malformed SIM slot status");
  const guint8 *v = b->data;
  size_t n = b->len, off = 1;
  if (n < 1)
    goto bad;
  o = air_ok();
  unsigned ns = v[0];
  json_object *slots = json_object_new_array();
  json_object_object_add(o, "slots", slots);
  for (unsigned i = 0; i < ns; i++) {
    if (off + 10 > n)
      goto bad;
    guint32 cs = le32(v + off), st = le32(v + off + 4);
    unsigned l = v[off + 8], il = v[off + 9];
    if (off + 10 + il > n)
      goto bad;
    json_object *x = json_object_new_object();
    air_num(x, "physical", i + 1);
    air_num(x, "card_state", cs);
    air_bool(x, "card_present", cs == 2);
    air_num(x, "slot_state", st);
    air_bool(x, "active", st == 1);
    air_num(x, "logical", l);
    json_object_array_add(slots, x);
    off += 10 + il;
  }
  g_byte_array_unref(b);
  return o;
bad:
  if (o)
    json_object_put(o);
  g_byte_array_unref(b);
  return air_error("INVALID_SLOT", "Malformed SIM slot status");
}
static gboolean ber_next(const guint8 *v, size_t n, size_t *off,
                         unsigned *tag, const guint8 **val, size_t *len) {
  size_t i = *off;
  if (i >= n)
    return FALSE;
  *tag = v[i++];
  if ((*tag & 0x1f) == 0x1f) {
    if (i >= n)
      return FALSE;
    *tag = (*tag << 8) | v[i++];
  }
  if (i >= n)
    return FALSE;
  size_t l = v[i++];
  if (l & 0x80) {
    unsigned k = (unsigned)(l & 0x7f);
    if (!k || k > 2 || i + k > n)
      return FALSE;
    l = 0;
    while (k--)
      l = (l << 8) | v[i++];
  }
  if (l > n - i)
    return FALSE;
  *val = v + i;
  *len = l;
  *off = i + l;
  return TRUE;
}
static gboolean ef_dir_children(const guint8 *v, size_t n, json_object *cur) {
  size_t off = 0;
  while (off < n) {
    unsigned tag;
    const guint8 *val;
    size_t len;
    if (!ber_next(v, n, &off, &tag, &val, &len))
      return FALSE;
    if (tag == 0x61) {
      if (!ef_dir_children(val, len, cur))
        return FALSE;
    } else if (tag == 0x4f) {
      char *h = hex_encode(val, len);
      air_text(cur, "aid", h);
      g_free(h);
    } else if (tag == 0x50) {
      char *s = g_strndup((const char *)val, len);
      for (char *p = s; *p; p++)
        if ((unsigned char)*p < 0x20 || (unsigned char)*p == 0x7f)
          *p = '?';
      air_text(cur, "label", s);
      g_free(s);
    }
  }
  return TRUE;
}
json_object *sim_ef_dir_decode(const char *hex) {
  GByteArray *b = hex_decode(hex, NULL);
  if (!b)
    return air_error("INVALID_DIR", "Malformed EF_DIR record");
  const guint8 *v = b->data;
  size_t blen = b->len, n = 0;
  json_object *o = air_ok();
  json_object *arr = json_object_new_array();
  json_object_object_add(o, "profiles", arr);
  if (blen >= 2) {
    size_t l = le16(v);
    v += 2;
    n = l <= blen - 2 ? l : blen - 2;
  }
  size_t off = 0;
  while (off < n) {
    unsigned tag;
    const guint8 *val;
    size_t len, start = off;
    if (!ber_next(v, n, &off, &tag, &val, &len)) {
      off = start + 1;
      continue;
    }
    if (tag != 0x61)
      continue;
    json_object *cur = json_object_new_object();
    if (!ef_dir_children(val, len, cur)) {
      json_object_put(cur);
      continue;
    }
    if (*air_str(cur, "aid"))
      json_object_array_add(arr, cur);
    else
      json_object_put(cur);
  }
  g_byte_array_unref(b);
  return o;
}
