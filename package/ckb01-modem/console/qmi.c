/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native asynchronous QMI14. No CTL SYNC, WDS, PDC, reset or AT fallback.
 */
#include "daemon.h"
#include "modem.h"
#include <string.h>
#include <time.h>
#include <unistd.h>
static const guint8 services[] = {3, 2, 11};
static void sim_auto_check(AirService *s);
static guint16 u16(const guint8 *p) { return p[0] | (p[1] << 8); }
GByteArray *air_field(json_object *o, const char *key) {
  json_object *t = NULL;
  return json_object_object_get_ex(o, "tlvs", &t) ? air_unhex(air_str(t, key))
                                                  : NULL;
}
QmiMessage *air_request(AirService *s, guint8 service, guint16 msg) {
  for (unsigned i = 0; i < G_N_ELEMENTS(services); i++)
    if (services[i] == service && s->clients[i])
      return qmi_message_new(service, qmi_client_get_cid(s->clients[i]),
                             ++s->tid, msg);
  return NULL;
}
typedef struct {
  AirService *s;
  AirQmiDone cb;
  gpointer data;
} Call;
static void command_done(GObject *object, GAsyncResult *result, gpointer user) {
  Call *c = user;
  AirService *s = c->s;
  GError *e = NULL;
  QmiMessage *m =
      qmi_device_command_full_finish(QMI_DEVICE(object), result, &e);
  json_object *o = m ? decode_message(m, &e) : NULL;
  if (!o) {
    o = air_error("QMI_TRANSPORT", e ? e->message : "Malformed QMI response");
    s->transport_errors++;
  } else
    s->transport_errors = 0;
  if (m)
    qmi_message_unref(m);
  g_clear_error(&e);
  s->qpending--;
  if (c->cb)
    c->cb(s, o, c->data);
  json_object_put(o);
  g_free(c);
}
void air_qcall(AirService *s, QmiMessage *q, unsigned timeout, AirQmiDone cb,
               gpointer data) {
  if (!q || !s->device || s->stopping) {
    if (q)
      qmi_message_unref(q);
    json_object *o = air_error("QMI_TRANSPORT", "QMI client unavailable");
    if (cb)
      cb(s, o, data);
    json_object_put(o);
    return;
  }
  Call *c = g_new0(Call, 1);
  c->s = s;
  c->cb = cb;
  c->data = data;
  s->qpending++;
  qmi_device_command_full(s->device, q, NULL, timeout, s->cancel, command_done,
                          c);
  qmi_message_unref(q);
}
static void stamp(json_object *o) {
  air_num(o, "observed_at", time(NULL));
  air_text(o, "source", "QMI14");
}
static void cache_raw(AirService *s, const char *name, json_object *o) {
  stamp(o);
  json_object_object_add(s->cache, name, json_object_get(o));
}
static void signal_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  json_object *sig = air_signal_decode(o);
  stamp(sig);
  json_object_object_add(s->cache, "signal", sig);
  cache_raw(s, "signal_raw", o);
}
static void rf_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  GByteArray *b = air_field(o, "11"), *w = air_field(o, "12");
  char *bh = b ? air_hex(b->data, b->len) : g_strdup(""),
       *wh = w ? air_hex(w->data, w->len) : g_strdup("");
  json_object *rf = air_rf_decode(bh, wh);
  stamp(rf);
  if (b)
    g_byte_array_unref(b);
  if (w)
    g_byte_array_unref(w);
  g_free(bh);
  g_free(wh);
  json_object_object_add(s->cache, "rf", rf);
  cache_raw(s, "rf_raw", o);
}
static void txrx_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  json_object *r = NULL;
  if (air_int(o, "ok")) {
    json_object *t = NULL;
    GString *hex = g_string_new(NULL);
    json_object_object_get_ex(o, "tlvs", &t);
    const char *keys[] = {"10", "11", "12", "15", "16"};
    for (unsigned i = 0; i < G_N_ELEMENTS(keys); i++) {
      const char *v = air_str(t, keys[i]);
      if (*v)
        g_string_append_printf(hex, "%s%02x%02x%s", keys[i],
                               (unsigned)(strlen(v) / 2) & 255,
                               (unsigned)(strlen(v) / 2) >> 8, v);
    }
    r = air_txrx_decode(hex->str);
    g_string_free(hex, TRUE);
  } else {
    r = air_error(air_int(o, "protocol_error") == 93 ? "INACTIVE_RADIO"
                                                     : "QMI_ERROR",
                  "TX/RX query unavailable");
    air_num(r, "protocol_error", air_int(o, "protocol_error"));
  }
  stamp(r);
  json_object_object_add(s->cache, "antenna", r);
  cache_raw(s, "antenna_raw", o);
}
static void identity_done(AirService *s, json_object *o, gpointer data) {
  const char *key = data;
  GByteArray *v = air_field(o, "01");
  if (air_int(o, "ok") && v && v->len < 256) {
    char *str = g_strndup((const char *)v->data, v->len);
    air_text(s->cache, key, str);
    g_free(str);
  }
  if (v)
    g_byte_array_unref(v);
  if (!strcmp(key, "revision")) {
    stamp(o);
    air_bool(s->cache, "dms_live", air_int(o, "ok"));
    cache_raw(s, "dms", o);
  }
}
static void band_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  cache_raw(s, "hardware_bands", o);
}
static json_object *sim_decoded(AirService *s, const char *cache,
                                const char *key,
                                json_object *(*decode)(const char *)) {
  json_object *raw = NULL, *tlvs = NULL;
  if (!json_object_object_get_ex(s->cache, cache, &raw) || !raw)
    return NULL;
  if (!json_object_object_get_ex(raw, "tlvs", &tlvs) || !tlvs)
    return NULL;
  const char *h = air_str(tlvs, key);
  return *h ? decode(h) : NULL;
}
static unsigned sim_active_slot(json_object *slots, unsigned *logical) {
  json_object *a = NULL;
  if (!slots || !json_object_object_get_ex(slots, "slots", &a))
    return 0;
  for (size_t i = 0; i < json_object_array_length(a); i++) {
    json_object *x = json_object_array_get_idx(a, i);
    if (air_int(x, "active")) {
      if (logical)
        *logical = air_int(x, "logical");
      return air_int(x, "physical");
    }
  }
  return 0;
}
static gboolean sim_slot_ready(json_object *cards, unsigned slot) {
  json_object *c = NULL;
  if (!cards || !json_object_object_get_ex(cards, "cards", &c))
    return FALSE;
  for (size_t i = 0; i < json_object_array_length(c); i++) {
    json_object *card = json_object_array_get_idx(c, i);
    if (air_int(card, "slot") != (int64_t)slot)
      continue;
    json_object *apps = NULL;
    if (!json_object_object_get_ex(card, "apps", &apps))
      return FALSE;
    for (size_t j = 0; j < json_object_array_length(apps); j++)
      if (air_int(json_object_array_get_idx(apps, j), "state") == 7)
        return TRUE;
  }
  return FALSE;
}
static void sim_auto_switch_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  cache_raw(s, "sim_auto_switch", o);
  if (air_int(o, "ok"))
    air_sim_refresh(s);
}
static void sim_auto_check(AirService *s) {
  if (strcmp(s->sim_mode, "auto") || !s->control_ready || s->stopping ||
      s->sim_dir_busy)
    return;
  if (air_job_running(s->sim_job) || air_job_running(s->radio_job) ||
      air_job_running(s->cell_job))
    return;
  gint64 now = g_get_monotonic_time();
  if (s->sim_auto_tried && now - s->sim_auto_tried < 60 * G_USEC_PER_SEC)
    return;
  json_object *slots = sim_decoded(s, "sim_slots", "10", sim_slot_status_decode);
  json_object *cards = sim_decoded(s, "sim", "10", sim_card_status_decode);
  if (!slots || !cards) {
    if (slots)
      json_object_put(slots);
    if (cards)
      json_object_put(cards);
    return;
  }
  s->sim_auto_tried = now;
  unsigned logical = 0;
  unsigned active = sim_active_slot(slots, &logical);
  if (active && logical && !sim_slot_ready(cards, active)) {
    json_object *arr = NULL;
    json_object_object_get_ex(slots, "slots", &arr);
    unsigned target = 0;
    for (size_t i = 0; i < json_object_array_length(arr); i++) {
      json_object *x = json_object_array_get_idx(arr, i);
      unsigned p = air_int(x, "physical");
      if (p == active || !air_int(x, "card_present") ||
          !sim_slot_ready(cards, p))
        continue;
      target = p;
      break;
    }
    if (target) {
      QmiMessage *q = air_request(s, 11, 0x46);
      if (q) {
        add8(q, 1, logical);
        add32(q, 2, target);
        air_qcall(s, q, 10, sim_auto_switch_done, NULL);
      }
    }
  }
  json_object_put(slots);
  json_object_put(cards);
}
static void sim_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  cache_raw(s, "sim", o);
  sim_auto_check(s);
}
static void sim_slots_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  cache_raw(s, "sim_slots", o);
  sim_auto_check(s);
}
static guint8 sim_session(AirService *s) {
  json_object *slots = sim_decoded(s, "sim_slots", "10", sim_slot_status_decode);
  unsigned active = sim_active_slot(slots, NULL);
  if (slots)
    json_object_put(slots);
  return active == 2 ? 7 : 6;
}
static QmiMessage *sim_read_record(AirService *s, guint8 session,
                                   guint16 record) {
  QmiMessage *q = air_request(s, 11, 0x21);
  if (q) {
    guint8 si[2] = {session, 0};
    guint8 fid[3] = {0x00, 0x2f, 0x00};
    guint8 rr[4] = {record & 0xff, (guint8)(record >> 8), 0x3f, 0x00};
    qmi_message_add_raw_tlv(q, 0x01, si, 2, NULL);
    qmi_message_add_raw_tlv(q, 0x02, fid, 3, NULL);
    qmi_message_add_raw_tlv(q, 0x03, rr, 4, NULL);
  }
  return q;
}
static void sim_dir_done2(AirService *s, json_object *o, gpointer data) {
  (void)data;
  cache_raw(s, "sim_dir2", o);
  s->sim_dir_busy = FALSE;
}
static void sim_dir_done1(AirService *s, json_object *o, gpointer data) {
  (void)data;
  cache_raw(s, "sim_dir1", o);
  if (air_int(o, "ok"))
    air_qcall(s, sim_read_record(s, sim_session(s), 2), 8, sim_dir_done2, NULL);
  else
    s->sim_dir_busy = FALSE;
}
static void sim_dir_start(AirService *s) {
  if (s->sim_dir_busy || s->stopping)
    return;
  QmiMessage *q = sim_read_record(s, sim_session(s), 1);
  if (!q)
    return;
  s->sim_dir_busy = TRUE;
  air_qcall(s, q, 8, sim_dir_done1, NULL);
}
void air_sim_refresh(AirService *s) {
  if (!s->control_ready || !s->clients[2] || s->stopping)
    return;
  air_qcall(s, air_request(s, 11, 0x2f), 8, sim_done, NULL);
  air_qcall(s, air_request(s, 11, 0x47), 8, sim_slots_done, NULL);
  sim_dir_start(s);
}
static void update_iccid(AirService *s, const char *iccid) {
  g_strlcpy(s->iccid, iccid, sizeof(s->iccid));
}
static QmiMessage *read_iccid(AirService *s) {
  QmiMessage *q = air_request(s, 11, 0x20);
  if (q) {
    addhex(q, 1, "0600");
    addhex(q, 2, "e22f02003f");
    addhex(q, 3, "00000000");
  }
  return q;
}
static void uim_iccid_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  GByteArray *v = air_field(o, "11");
  char iccid[80] = {0};
  if (air_int(o, "ok") && v) {
    char *h = air_hex(v->data, v->len);
    json_object *decoded = air_iccid_decode(h);
    g_strlcpy(iccid, air_str(decoded, "iccid"), sizeof(iccid));
    json_object_put(decoded);
    g_free(h);
  }
  if (v)
    g_byte_array_unref(v);
  update_iccid(s, iccid);
  cache_raw(s, "iccid_read", o);
}
static void iccid_done(AirService *s, json_object *o, gpointer data) {
  (void)data;
  GByteArray *v = air_field(o, "01");
  gboolean valid =
      air_int(o, "ok") && v && v->len > 0 && v->len < sizeof(s->iccid);
  if (valid)
    for (unsigned i = 0; i < v->len; i++)
      if (!g_ascii_isdigit(v->data[i]))
        valid = FALSE;
  if (valid) {
    char iccid[80];
    memcpy(iccid, v->data, v->len);
    iccid[v->len] = 0;
    update_iccid(s, iccid);
  } else {
    air_qcall(s, read_iccid(s), 8, uim_iccid_done, NULL);
  }
  if (v)
    g_byte_array_unref(v);
}
static void indication(QmiDevice *device, QmiMessage *m, gpointer data) {
  (void)device;
  AirService *s = data;
  if (s->stopping) return;
  if (s->clients[2] && qmi_message_get_service(m) == 11 &&
      qmi_message_get_client_id(m) == qmi_client_get_cid(s->clients[2]) &&
      qmi_message_get_message_id(m) == 0x32) {
    update_iccid(s, "");
    air_qcall(s, read_iccid(s), 8, uim_iccid_done, NULL);
  }
}
static void allocate_next(AirService *s);
static void allocated(GObject *obj, GAsyncResult *res, gpointer data) {
  AirService *s = data;
  GError *e = NULL;
  QmiClient *c = qmi_device_allocate_client_finish(QMI_DEVICE(obj), res, &e);
  s->qpending--;
  s->clients[s->allocation++] = c;
  if (e) {
    g_printerr("QMI service allocation: %s\n", e->message);
    g_clear_error(&e);
  }
  allocate_next(s);
}
static void allocate_next(AirService *s) {
  if (s->stopping) {
    s->opening = FALSE;
    return;
  }
  if (s->allocation < G_N_ELEMENTS(services)) {
    s->qpending++;
    qmi_device_allocate_client(s->device, services[s->allocation], QMI_CID_NONE,
                               10, s->cancel, allocated, s);
    return;
  }
  s->opening = FALSE;
  s->control_ready = s->clients[0] && s->clients[1];
  if (!s->control_ready)
    return;
  g_signal_connect(s->device, QMI_DEVICE_SIGNAL_INDICATION,
                   G_CALLBACK(indication), s);
  air_qcall(s, air_request(s, 2, 0x23), 8, identity_done, "revision");
  air_qcall(s, air_request(s, 2, 0x21), 8, identity_done, "manufacturer");
  air_qcall(s, air_request(s, 2, 0x22), 8, identity_done, "model");
  air_qcall(s, air_request(s, 2, 0x25), 8, identity_done, "imei");
  air_qcall(s, air_request(s, 2, 0x45), 8, band_done, NULL);
  air_qcall(s, air_request(s, 2, 0x3c), 8, iccid_done, NULL);
  if (s->clients[2]) {
    QmiMessage *u = air_request(s, 11, 0x2e);
    add32(u, 1, 1); /* Card-status indications. No change to the SIM. */
    air_qcall(s, u, 8, NULL, NULL);
  }
  air_sim_refresh(s);
}
static void opened(GObject *obj, GAsyncResult *res, gpointer data) {
  AirService *s = data;
  GError *e = NULL;
  s->qpending--;
  if (!qmi_device_open_finish(QMI_DEVICE(obj), res, &e)) {
    g_printerr("QMI open: %s\n", e->message);
    g_clear_error(&e);
    g_clear_object(&s->device);
    s->opening = FALSE;
    return;
  }
  s->allocation = 0;
  allocate_next(s);
}
static void created(GObject *obj, GAsyncResult *res, gpointer data) {
  (void)obj;
  AirService *s = data;
  GError *e = NULL;
  s->qpending--;
  s->device = qmi_device_new_finish(res, &e);
  if (!s->device || s->stopping) {
    if (e) {
      g_printerr("QMI device: %s\n", e->message);
      g_clear_error(&e);
    }
    s->opening = FALSE;
    return;
  }
  s->qpending++;
  qmi_device_open(s->device, QMI_DEVICE_OPEN_FLAGS_PROXY, 10, s->cancel, opened,
                  s);
}
void air_qmi_shutdown(AirService *s) {
  s->control_ready = FALSE;
  g_cancellable_cancel(s->cancel);
  if (s->qpending || s->opening)
    return;
  if (s->device) {
    for (unsigned i = 0; i < G_N_ELEMENTS(s->clients); i++)
      if (s->clients[i]) {
        qmi_device_release_client(s->device, s->clients[i],
                                  QMI_DEVICE_RELEASE_CLIENT_FLAGS_RELEASE_CID,
                                  3, NULL, NULL, NULL);
        g_clear_object(&s->clients[i]);
      }
    qmi_device_close_async(s->device, 3, NULL, NULL, NULL);
    g_clear_object(&s->device);
  }
  g_cancellable_reset(s->cancel);
  s->transport_errors = 0;
}
void air_qmi_tick(AirService *s) {
  if (s->stopping)
    return;
  if (s->transport_errors >= 3 ||
      (s->device && !s->opening && !s->control_ready && !s->qpending)) {
    air_qmi_shutdown(s);
    return;
  }
  if (!s->device && !s->opening) {
    char *path = g_build_filename(s->state_dir, "ckb01-modem-ready.json", NULL);
    json_object *ready = json_object_from_file(path);
    g_free(path);
    gboolean gate = air_int(ready, "ok") && air_int(ready, "qmi") &&
                    air_int(ready, "qrtr") && air_int(ready, "management");
    if (ready)
      json_object_put(ready);
    if (!gate)
      return;
    json_object *found = discover();
    const char *control = jstr(found, "control");
    if (good(found) && *control) {
      GFile *f = g_file_new_for_path(control);
      s->opening = TRUE;
      s->qpending++;
      qmi_device_new(f, s->cancel, created, s);
      g_object_unref(f);
    }
    json_object_put(found);
    return;
  }
  if (!s->control_ready || s->qpending > 12)
    return;
  air_qcall(s, air_request(s, 3, 0x4f), 8, signal_done, NULL);
  air_qcall(s, air_request(s, 3, 0x31), 8, rf_done, NULL);
  QmiMessage *q = air_request(s, 3, 0x5a);
  json_object *signal = NULL;
  json_object_object_get_ex(s->cache, "signal", &signal);
  if (q)
    add8(q, 1, !strcmp(air_str(signal, "rat"), "lte") ? 8 : 12);
  air_qcall(s, q, 8, txrx_done, NULL);
  if (s->cycle % 3 == 0)
    air_qcall(s, air_request(s, 2, 0x23), 8, identity_done, "revision");
  if (s->cycle % 12 == 0) {
    air_qcall(s, air_request(s, 2, 0x3c), 8, iccid_done, NULL);
    air_qcall(s, air_request(s, 11, 0x2f), 8, sim_done, NULL);
    air_qcall(s, air_request(s, 11, 0x47), 8, sim_slots_done, NULL);
    sim_dir_start(s);
  }
}
