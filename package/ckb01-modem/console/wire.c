/* SPDX-License-Identifier: GPL-2.0-or-later
 * UIM ICCID read-result layout used by the management daemon.
 */
#include "console.h"
static unsigned u16(const guint8 *p) { return p[0] | (p[1] << 8); }
json_object *air_iccid_decode(const char *hex) {
  GByteArray *b = air_unhex(hex);
  json_object *o = NULL;
  if (b && b->len >= 3 && b->len <= 24 && u16(b->data) == b->len - 2) {
    GString *id = g_string_new(NULL);
    static const char h[] = "0123456789abcdef";
    for (unsigned i = 2; i < b->len; i++) {
      g_string_append_c(id, h[b->data[i] & 15]);
      g_string_append_c(id, h[b->data[i] >> 4]);
    }
    while (id->len && id->str[id->len - 1] == 'f')
      g_string_truncate(id, id->len - 1);
    if (id->len) {
      o = air_ok();
      air_text(o, "iccid", id->str);
    }
    g_string_free(id, TRUE);
  }
  if (b)
    g_byte_array_unref(b);
  return o ? o : air_error("INVALID_ICCID", "Malformed UIM ICCID read result");
}
