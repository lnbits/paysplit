#include "lnbits_host.h"
#include "paysplit.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SOURCE_TABLE "sources"
#define TARGET_TABLE "targets"
#define SPLIT_TABLE "splits"
#define EXT_ID "paysplit"
#define EVENT_TRANSFERS 10
#define NOTIFY_EMAIL 1
#define NOTIFY_NOSTR 2
#define NOTIFY_TELEGRAM 4

typedef struct {
  char *id;
  char *wallet_id;
  char *wallet_name;
  int64_t max_amount;
  int64_t fee_reserve_sat;
  uint32_t service_fee_bps;
  uint32_t internal_fee_bps;
  bool enabled;
  unsigned int notification_channels;
  uint64_t created_at;
  uint64_t updated_at;
} Source;

typedef struct {
  char *id;
  char *source_wallet_id;
  char *alias;
  char *lnurl;
  double percent;
  uint64_t created_at;
  uint64_t updated_at;
} Target;

typedef struct {
  Target *items;
  size_t len;
} TargetList;

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} Buffer;

static char *xstrdup(const char *value) {
  if (!value) {
    value = "";
  }
  size_t len = strlen(value);
  char *copy = malloc(len + 1);
  if (!copy) {
    return NULL;
  }
  memcpy(copy, value, len + 1);
  return copy;
}

static char *paysplit_string_to_c(const paysplit_string_t *value) {
  char *copy = malloc(value->len + 1);
  if (!copy) {
    return xstrdup("");
  }
  memcpy(copy, value->ptr, value->len);
  copy[value->len] = '\0';
  return copy;
}

static char *copy_paysplit_string(const paysplit_string_t *value) {
  char *copy = paysplit_string_to_c(value);
  return copy ? copy : xstrdup("");
}

static char *copy_optional_paysplit_string(paysplit_option_string_t *value) {
  return value->is_some ? copy_paysplit_string(&value->val) : xstrdup("");
}

static void paysplit_return_string(paysplit_string_t *ret, char *value) {
  if (!value) {
    value = xstrdup("");
  }
  ret->ptr = (uint8_t *)value;
  ret->len = strlen(value);
}

static void buffer_init(Buffer *buffer) {
  buffer->cap = 1024;
  buffer->len = 0;
  buffer->data = malloc(buffer->cap);
  if (buffer->data) {
    buffer->data[0] = '\0';
  }
}

static void buffer_grow(Buffer *buffer, size_t needed) {
  if (needed <= buffer->cap) {
    return;
  }
  while (buffer->cap < needed) {
    buffer->cap *= 2;
  }
  buffer->data = realloc(buffer->data, buffer->cap);
}

static void buffer_append(Buffer *buffer, const char *format, ...) {
  if (!buffer->data) {
    return;
  }
  while (true) {
    va_list args;
    va_start(args, format);
    int written = vsnprintf(
      buffer->data + buffer->len, buffer->cap - buffer->len, format, args);
    va_end(args);
    if (written < 0) {
      return;
    }
    size_t next_len = buffer->len + (size_t)written;
    if (next_len < buffer->cap) {
      buffer->len = next_len;
      return;
    }
    buffer_grow(buffer, next_len + 1);
  }
}

static char *json_escape(const char *value) {
  Buffer buffer;
  buffer_init(&buffer);
  for (const char *cursor = value ? value : ""; *cursor; cursor++) {
    unsigned char ch = (unsigned char)*cursor;
    switch (ch) {
      case '\\':
        buffer_append(&buffer, "\\\\");
        break;
      case '"':
        buffer_append(&buffer, "\\\"");
        break;
      case '\n':
        buffer_append(&buffer, "\\n");
        break;
      case '\r':
        buffer_append(&buffer, "\\r");
        break;
      case '\t':
        buffer_append(&buffer, "\\t");
        break;
      default:
        if (ch < 0x20) {
          buffer_append(&buffer, "\\u%04x", ch);
        } else {
          buffer_append(&buffer, "%c", ch);
        }
    }
  }
  return buffer.data;
}

// Each invocation gets its own component instance. Never keep a transaction
// open across wallet or network calls.
static lnbits_extension_host_transaction_t transaction;

static void start_transaction(void) {
  lnbits_extension_host_storage_start_transaction(&transaction);
  if (!transaction.tx_id.len) abort();
}

static void bind_transaction(paysplit_option_string_t *field) {
  if (transaction.tx_id.len) {
    field->is_some = true;
    char *id = copy_paysplit_string(&transaction.tx_id);
    paysplit_string_dup(&field->val, id);
    free(id);
  }
}

static bool finish_transaction(bool commit) {
  lnbits_extension_host_outcome_t result = {0};
  if (commit) lnbits_extension_host_storage_commit_transaction(&transaction, &result);
  else lnbits_extension_host_storage_rollback_transaction(&transaction, &result);
  lnbits_extension_host_transaction_free(&transaction);
  transaction = (lnbits_extension_host_transaction_t){0};
  return result.ok;
}

char *lnbits_storage_get(const char *table, const char *id) {
  lnbits_extension_host_storage_get_request_t request = {0};
  lnbits_extension_host_storage_get_response_t response = {0};
  bind_transaction(&request.tx_id);
  paysplit_string_dup(&request.table, table);
  paysplit_string_dup(&request.id, id);
  lnbits_extension_host_storage_get(&request, &response);
  lnbits_extension_host_storage_get_request_free(&request);
  if (!response.data_json.is_some) {
    return NULL;
  }
  char *data = copy_paysplit_string(&response.data_json.val);
  lnbits_extension_host_storage_get_response_free(&response);
  return data;
}

bool lnbits_storage_set(const char *table, const char *data_json) {
  lnbits_extension_host_storage_set_request_t request = {0};
  lnbits_extension_host_storage_set_response_t response = {0};
  bind_transaction(&request.tx_id);
  paysplit_string_dup(&request.table, table);
  paysplit_string_dup(&request.data_json, data_json);
  lnbits_extension_host_storage_set(&request, &response);
  lnbits_extension_host_storage_set_request_free(&request);
  return response.ok;
}

char *lnbits_storage_get_paginated(
  const char *table,
  const char *filters_json,
  const char *search,
  const char *search_fields_json,
  const char *sort_by,
  bool descending,
  uint32_t limit,
  uint32_t offset
) {
  (void)search_fields_json;
  lnbits_extension_host_storage_paginated_request_t request = {0};
  lnbits_extension_host_storage_paginated_response_t response = {0};
  bind_transaction(&request.tx_id);
  paysplit_string_dup(&request.table, table);
  paysplit_string_dup(&request.filters_json, filters_json);
  paysplit_string_dup(&request.search, search);
  request.search_fields.ptr = NULL;
  request.search_fields.len = 0;
  paysplit_string_dup(&request.sort_by, sort_by);
  request.descending = descending;
  request.limit = limit;
  request.offset = offset;
  lnbits_extension_host_storage_get_paginated(&request, &response);
  lnbits_extension_host_storage_paginated_request_free(&request);
  char *rows = copy_paysplit_string(&response.rows_json);
  lnbits_extension_host_storage_paginated_response_free(&response);
  return rows;
}

bool lnbits_storage_delete(const char *table, const char *id) {
  lnbits_extension_host_storage_delete_request_t request = {0};
  lnbits_extension_host_storage_delete_response_t response = {0};
  bind_transaction(&request.tx_id);
  paysplit_string_dup(&request.table, table);
  paysplit_string_dup(&request.id, id);
  lnbits_extension_host_storage_delete(&request, &response);
  lnbits_extension_host_storage_delete_request_free(&request);
  return response.ok;
}

char *lnbits_random_id(const char *prefix) {
  lnbits_extension_host_random_id_request_t request = {0};
  lnbits_extension_host_random_id_response_t response = {0};
  paysplit_string_dup(&request.prefix, prefix);
  lnbits_extension_host_random_id(&request, &response);
  lnbits_extension_host_random_id_request_free(&request);
  char *id = copy_paysplit_string(&response.id);
  lnbits_extension_host_random_id_response_free(&response);
  return id;
}

uint64_t lnbits_now(void) {
  lnbits_extension_host_now_response_t response = {0};
  lnbits_extension_host_now(&response);
  return response.timestamp;
}

void lnbits_log(const char *level, const char *message) {
  lnbits_extension_host_log_request_t request = {0};
  lnbits_extension_host_log_response_t response = {0};
  paysplit_string_dup(&request.level, level);
  paysplit_string_dup(&request.message, message);
  lnbits_extension_host_log(&request, &response);
  lnbits_extension_host_log_request_free(&request);
}

static void send_user_notification(const char *type, const char *message) {
  size_t remaining = strlen(message);
  while (remaining) {
    size_t length = remaining;
    if (length > 4096) {
      length = 4096;
      // Keep UTF-8 characters and split lines intact where possible.
      while (((unsigned char)message[length] & 0xc0) == 0x80) {
        length--;
      }
      for (size_t i = length; i > 0; i--) {
        if (message[i - 1] == '\n') {
          length = i;
          break;
        }
      }
      if (strcmp(type, "telegram") == 0) {
        size_t backslashes = 0;
        while (backslashes < length && message[length - backslashes - 1] == '\\') {
          backslashes++;
        }
        length -= backslashes % 2;
      }
    }
    lnbits_extension_host_send_user_notification_request_t request = {0};
    lnbits_extension_host_send_user_notification_response_t response = {0};
    paysplit_string_dup(&request.type, type);
    request.message.ptr = malloc(length);
    request.message.len = length;
    memcpy(request.message.ptr, message, length);
    lnbits_extension_host_notifications_send_user_notification(&request, &response);
    lnbits_extension_host_send_user_notification_request_free(&request);
    message += length;
    remaining -= length;
  }
}

static void send_payment_notifications(const char *message, unsigned int channels) {
  if (channels & NOTIFY_EMAIL) {
    send_user_notification("email", message);
  }
  if (channels & NOTIFY_NOSTR) {
    send_user_notification("nostr", message);
  }
  if (!(channels & NOTIFY_TELEGRAM)) {
    return;
  }

  // LNbits sends Telegram messages with legacy Markdown enabled.
  Buffer telegram;
  buffer_init(&telegram);
  for (const char *cursor = message; *cursor; cursor++) {
    if (strchr("_*`[\\", *cursor)) {
      buffer_append(&telegram, "\\");
    }
    buffer_append(&telegram, "%c", *cursor);
  }
  send_user_notification("telegram", telegram.data);
  free(telegram.data);
}

char *lnbits_list_user_wallets_json(void) {
  lnbits_extension_host_list_user_wallets_response_t response = {0};
  lnbits_extension_host_list_user_wallets(&response);
  Buffer buffer;
  buffer_init(&buffer);
  buffer_append(&buffer, "{\"wallets\":[");
  for (size_t i = 0; i < response.wallets.len; i++) {
    lnbits_extension_host_user_wallet_summary_t *wallet = &response.wallets.ptr[i];
    char *id = copy_paysplit_string(&wallet->id);
    char *name = copy_paysplit_string(&wallet->name);
    char *currency = copy_optional_paysplit_string(&wallet->currency);
    char *escaped_id = json_escape(id);
    char *escaped_name = json_escape(name);
    char *escaped_currency = json_escape(currency);
    buffer_append(
      &buffer,
      "%s{\"id\":\"%s\",\"name\":\"%s\",\"recipient\":%s,\"currency\":",
      i ? "," : "",
      escaped_id,
      escaped_name,
      wallet->receiving_ready && wallet->wallet_type.len == 9 &&
        !memcmp(wallet->wallet_type.ptr, "lightning", 9) ? "true" : "false");
    if (wallet->currency.is_some) {
      buffer_append(&buffer, "\"%s\"}", escaped_currency);
    } else {
      buffer_append(&buffer, "null}");
    }
    free(id);
    free(name);
    free(currency);
    free(escaped_id);
    free(escaped_name);
    free(escaped_currency);
  }
  buffer_append(&buffer, "]}");
  lnbits_extension_host_list_user_wallets_response_free(&response);
  return buffer.data;
}

static char *ok_json(const char *data_json) {
  Buffer buffer;
  buffer_init(&buffer);
  buffer_append(&buffer, "{\"ok\":true,\"data\":%s}", data_json ? data_json : "{}");
  return buffer.data;
}

static char *error_json(const char *message) {
  char *escaped = json_escape(message);
  Buffer buffer;
  buffer_init(&buffer);
  buffer_append(&buffer, "{\"ok\":false,\"error\":\"%s\"}", escaped ? escaped : "");
  free(escaped);
  return buffer.data;
}

static const char *skip_ws(const char *json) {
  while (json && isspace((unsigned char)*json)) {
    json++;
  }
  return json;
}

static const char *json_field(const char *json, const char *key) {
  int depth = 0;
  for (const char *p = json ? json : ""; *p; p++) {
    if (*p == '{' || *p == '[') depth++;
    else if (*p == '}' || *p == ']') depth--;
    else if (*p == '"') {
      const char *start = ++p;
      while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        p++;
      }
      if (!*p) break;
      if (depth == 1 && (size_t)(p - start) == strlen(key) &&
          !memcmp(start, key, strlen(key))) {
        const char *colon = skip_ws(p + 1);
        if (*colon == ':') return skip_ws(colon + 1);
      }
    }
  }
  return NULL;
}

static char *json_string_value(const char *json, const char *key) {
  if (!json || !key) {
    return xstrdup("");
  }
  const char *pos = json_field(json, key);
  if (!pos) return xstrdup("");
  if (*pos != '"') {
    return xstrdup("");
  }
  pos++;
  Buffer buffer;
  buffer_init(&buffer);
  while (*pos && *pos != '"') {
    if (*pos == '\\' && pos[1]) {
      pos++;
      switch (*pos) {
        case 'n':
          buffer_append(&buffer, "\n");
          break;
        case 'r':
          buffer_append(&buffer, "\r");
          break;
        case 't':
          buffer_append(&buffer, "\t");
          break;
        default:
          buffer_append(&buffer, "%c", *pos);
      }
    } else {
      buffer_append(&buffer, "%c", *pos);
    }
    pos++;
  }
  return buffer.data;
}

static double json_number_value(const char *json, const char *key, double fallback) {
  const char *pos = json_field(json, key);
  if (!pos) return fallback;
  char *end = NULL;
  double value = strtod(pos, &end);
  return end == pos ? fallback : value;
}

static bool json_bool_value(const char *json, const char *key, bool fallback) {
  const char *pos = json_field(json, key);
  if (!pos) return fallback;
  if (strncmp(pos, "true", 4) == 0) {
    return true;
  }
  if (strncmp(pos, "false", 5) == 0) {
    return false;
  }
  return fallback;
}

static char *json_object_slice(const char *start) {
  if (!start || *start != '{') {
    return xstrdup("{}");
  }
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  const char *cursor = start;
  while (*cursor) {
    char ch = *cursor;
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
    } else if (ch == '"') {
      in_string = true;
    } else if (ch == '{') {
      depth++;
    } else if (ch == '}') {
      depth--;
      if (depth == 0) {
        size_t len = (size_t)(cursor - start + 1);
        char *copy = malloc(len + 1);
        memcpy(copy, start, len);
        copy[len] = '\0';
        return copy;
      }
    }
    cursor++;
  }
  return xstrdup("{}");
}

static char *json_array_slice(const char *json, const char *key) {
  const char *pos = json_field(json, key);
  if (!pos) return xstrdup("[]");
  if (*pos != '[') {
    return xstrdup("[]");
  }
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  const char *cursor = pos;
  while (*cursor) {
    char ch = *cursor;
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else if (ch == '"') {
        in_string = false;
      }
    } else if (ch == '"') {
      in_string = true;
    } else if (ch == '[') {
      depth++;
    } else if (ch == ']') {
      depth--;
      if (depth == 0) {
        size_t len = (size_t)(cursor - pos + 1);
        char *copy = malloc(len + 1);
        memcpy(copy, pos, len);
        copy[len] = '\0';
        return copy;
      }
    }
    cursor++;
  }
  return xstrdup("[]");
}

static unsigned int parse_notification_channels(const char *json, const char *key) {
  char *array = json_array_slice(json, key);
  const char *cursor = skip_ws(array + 1);
  unsigned int channels = 0;
  while (*cursor != ']') {
    if (*cursor != '"') {
      channels = 0;
      break;
    }
    const char *end = strchr(++cursor, '"');
    if (!end) {
      channels = 0;
      break;
    }
    size_t length = (size_t)(end - cursor);
    if (length == 5 && strncmp(cursor, "email", length) == 0) {
      channels |= NOTIFY_EMAIL;
    } else if (length == 5 && strncmp(cursor, "nostr", length) == 0) {
      channels |= NOTIFY_NOSTR;
    } else if (length == 8 && strncmp(cursor, "telegram", length) == 0) {
      channels |= NOTIFY_TELEGRAM;
    }
    cursor = skip_ws(end + 1);
    if (*cursor == ']') {
      break;
    }
    if (*cursor != ',') {
      channels = 0;
      break;
    }
    cursor = skip_ws(cursor + 1);
  }
  free(array);
  return channels;
}

static TargetList parse_targets_array(const char *array_json) {
  TargetList list = {0};
  const char *cursor = array_json ? array_json : "[]";
  while ((cursor = strchr(cursor, '{'))) {
    char *object = json_object_slice(cursor);
    list.items = realloc(list.items, sizeof(Target) * (list.len + 1));
    Target *target = &list.items[list.len++];
    target->id = json_string_value(object, "id");
    target->source_wallet_id = json_string_value(object, "source_wallet_id");
    target->alias = json_string_value(object, "alias");
    target->lnurl = json_string_value(object, "lnurl");
    target->percent = json_number_value(object, "percent", 0.0);
    target->created_at = (uint64_t)json_number_value(object, "created_at", 0);
    target->updated_at = (uint64_t)json_number_value(object, "updated_at", 0);
    cursor += strlen(object);
    free(object);
  }
  return list;
}

static void free_target_list(TargetList *list) {
  for (size_t i = 0; i < list->len; i++) {
    free(list->items[i].id);
    free(list->items[i].source_wallet_id);
    free(list->items[i].alias);
    free(list->items[i].lnurl);
  }
  free(list->items);
  list->items = NULL;
  list->len = 0;
}

static Source parse_source(const char *json) {
  Source source = {0};
  source.id = json_string_value(json, "id");
  source.wallet_id = json_string_value(json, "wallet_id");
  source.wallet_name = json_string_value(json, "wallet_name");
  source.fee_reserve_sat = (int64_t)json_number_value(json, "fee_reserve_sat", 0);
  source.service_fee_bps = (uint32_t)json_number_value(json, "service_fee_bps", 0);
  source.internal_fee_bps = (uint32_t)json_number_value(json, "internal_fee_bps", 0);
  source.max_amount = (int64_t)json_number_value(json, "max_amount", 0);
  source.enabled = json_bool_value(json, "enabled", false);
  source.notification_channels = parse_notification_channels(json, "notification_channels");
  source.created_at = (uint64_t)json_number_value(json, "created_at", 0);
  source.updated_at = (uint64_t)json_number_value(json, "updated_at", 0);
  return source;
}

static void free_source(Source *source) {
  free(source->id);
  free(source->wallet_id);
  free(source->wallet_name);
}

static bool looks_like_lnurl_target(const char *value) {
  if (!value || !*value) {
    return false;
  }
  if (strchr(value, '@')) {
    return true;
  }
  if (strncasecmp(value, "lnurl", 5) == 0) {
    return true;
  }
  return strncasecmp(value, "lightning:", 10) == 0;
}

static char *source_to_json(const Source *source) {
  char *id = json_escape(source->id);
  char *wallet_id = json_escape(source->wallet_id);
  char *wallet_name = json_escape(source->wallet_name);
  Buffer buffer;
  buffer_init(&buffer);
  buffer_append(
    &buffer,
    "{\"id\":\"%s\",\"wallet_id\":\"%s\",\"wallet_name\":\"%s\","
    "\"service_fee_bps\":%u,\"internal_fee_bps\":%u,"
    "\"max_amount\":%lld,\"fee_reserve_sat\":%lld,\"enabled\":%s,\"created_at\":%llu,\"updated_at\":%llu,"
    "\"notification_channels\":[",
    id,
    wallet_id,
    wallet_name,
    source->service_fee_bps,
    source->internal_fee_bps,
    (long long)source->max_amount,
    (long long)source->fee_reserve_sat,
    source->enabled ? "true" : "false",
    (unsigned long long)source->created_at,
    (unsigned long long)source->updated_at);
  const char *separator = "";
  const char *channels[] = {"email", "nostr", "telegram"};
  for (size_t i = 0; i < 3; i++) {
    if (source->notification_channels & (1u << i)) {
      buffer_append(&buffer, "%s\"%s\"", separator, channels[i]);
      separator = ",";
    }
  }
  buffer_append(&buffer, "]}");
  free(id);
  free(wallet_id);
  free(wallet_name);
  return buffer.data;
}

static char *target_to_json(const Target *target) {
  char *id = json_escape(target->id);
  char *source_wallet_id = json_escape(target->source_wallet_id);
  char *alias = json_escape(target->alias);
  char *lnurl = json_escape(target->lnurl);
  Buffer buffer;
  buffer_init(&buffer);
  buffer_append(
    &buffer,
    "{\"id\":\"%s\",\"source_wallet_id\":\"%s\",\"alias\":\"%s\","
    "\"lnurl\":\"%s\",\"percent\":%.2f,\"created_at\":%llu,\"updated_at\":%llu}",
    id,
    source_wallet_id,
    alias,
    lnurl,
    target->percent,
    (unsigned long long)target->created_at,
    (unsigned long long)target->updated_at);
  free(id);
  free(source_wallet_id);
  free(alias);
  free(lnurl);
  return buffer.data;
}

static char *targets_to_json(const TargetList *targets) {
  Buffer buffer;
  buffer_init(&buffer);
  buffer_append(&buffer, "[");
  for (size_t i = 0; i < targets->len; i++) {
    char *target_json = target_to_json(&targets->items[i]);
    buffer_append(&buffer, "%s%s", i ? "," : "", target_json);
    free(target_json);
  }
  buffer_append(&buffer, "]");
  return buffer.data;
}

static char *load_targets_for_wallet(const char *wallet_id) {
  char *wallet_id_escaped = json_escape(wallet_id);
  Buffer filters;
  buffer_init(&filters);
  buffer_append(
    &filters,
    "{\"source_wallet_id\":\"%s\"}",
    wallet_id_escaped ? wallet_id_escaped : "");
  free(wallet_id_escaped);

  char *rows = lnbits_storage_get_paginated(
    TARGET_TABLE,
    filters.data,
    "",
    "[]",
    "created_at",
    false,
    200,
    0);
  free(filters.data);
  return rows ? rows : xstrdup("[]");
}

char *list_wallets(const char *request_json) {
  (void)request_json;
  char *wallets_json = lnbits_list_user_wallets_json();
  char *response = ok_json(wallets_json ? wallets_json : "{\"wallets\":[]}");
  free(wallets_json);
  return response;
}

static bool valid_id(const char *id) {
  if (!id || !*id || strlen(id) > 128) return false;
  for (; *id; id++) if (!(isalnum((unsigned char)*id) || *id == '-' || *id == '_')) return false;
  return true;
}

static bool internal_target(const char *target) {
  return strncmp(target, "wallet:", 7) == 0;
}

static bool owned_lightning_wallet(const char *id) {
  if (!valid_id(id)) return false;
  lnbits_extension_host_list_user_wallets_response_t response = {0};
  lnbits_extension_host_list_user_wallets(&response);
  bool found = false;
  for (size_t i = 0; i < response.wallets.len; i++) {
    lnbits_extension_host_user_wallet_summary_t *w = &response.wallets.ptr[i];
    if (w->receiving_ready && w->wallet_type.len == 9 &&
        !memcmp(w->wallet_type.ptr, "lightning", 9) && w->id.len == strlen(id) &&
        !memcmp(w->id.ptr, id, w->id.len)) found = true;
  }
  lnbits_extension_host_list_user_wallets_response_free(&response);
  return found;
}

char *get_source(const char *request_json) {
  char *wallet_id = json_string_value(request_json, "walletId");
  if (!valid_id(wallet_id)) {
    free(wallet_id);
    return error_json("walletId is required.");
  }

  char *source_json = lnbits_storage_get(SOURCE_TABLE, wallet_id);
  char *targets_json = load_targets_for_wallet(wallet_id);
  Buffer filters;
  buffer_init(&filters);
  buffer_append(&filters, "{\"source_wallet_id\":\"%s\"}", wallet_id);
  double offset = json_number_value(request_json, "offset", 0);
  char *query = json_string_value(request_json, "offset");
  if (*query) {
    if (strspn(query, "0123456789") != strlen(query)) return error_json("Invalid history offset.");
    offset = strtod(query, NULL);
  }
  if (!isfinite(offset) || offset < 0 || offset > UINT32_MAX || floor(offset) != offset)
    return error_json("Invalid history offset.");
  char *recent = lnbits_storage_get_paginated(SPLIT_TABLE, filters.data, "", "[]",
                                               "created_at", true, 50, (uint32_t)offset);
  free(filters.data);
  Buffer data;
  buffer_init(&data);
  buffer_append(
    &data,
    "{\"source\":%s,\"targets\":%s,\"recent\":%s}",
    source_json ? source_json : "null",
    targets_json ? targets_json : "[]", recent ? recent : "[]");
  free(recent);

  free(wallet_id);
  free(source_json);
  free(targets_json);
  return ok_json(data.data);
}

static bool target_id_seen(TargetList *targets, const char *target_id) {
  for (size_t i = 0; i < targets->len; i++) {
    if (strcmp(targets->items[i].id, target_id) == 0) {
      return true;
    }
  }
  return false;
}

char *save_source(const char *request_json) {
  char *wallet_id = json_string_value(request_json, "walletId");
  char *wallet_name = json_string_value(request_json, "walletName");
  char *targets_array = json_array_slice(request_json, "targets");
  TargetList targets = parse_targets_array(targets_array);
  free(targets_array);

  if (!owned_lightning_wallet(wallet_id)) {
    free(wallet_id);
    free(wallet_name);
    free_target_list(&targets);
    return error_json("Select a source wallet.");
  }

  double reserve = json_number_value(request_json, "feeReserveSat",
                                     json_field(request_json, "feeReserveSat") ? NAN : 0);
  double maximum = json_number_value(request_json, "maxAmount",
                                     json_field(request_json, "maxAmount") ? NAN : 0);
  if (!isfinite(reserve) || reserve < 0 || reserve > 2100000000000000.0 ||
      !isfinite(maximum) || maximum < 0 || maximum > 2100000000000000.0 ||
      floor(reserve) != reserve || floor(maximum) != maximum) {
    return error_json("Use nonnegative whole sats for reserve and maximum.");
  }
  double service = json_number_value(request_json, "serviceFeeBps",
                                     json_field(request_json, "serviceFeeBps") ? NAN : 0);
  double internal = json_number_value(request_json, "internalFeeBps",
                                      json_field(request_json, "internalFeeBps") ? NAN : 0);
  if (!isfinite(service) || service < 0 || service > 10000 || floor(service) != service ||
      !isfinite(internal) || internal < 0 || internal > 10000 || floor(internal) != internal)
    return error_json("Use whole basis points between 0 and 10000 for service fees.");
  if (targets.len > 20) return error_json("Too many targets.");
  if (targets.len > EVENT_TRANSFERS) {
    // Older versions accepted up to 20 external recipients. Allow their
    // owners to edit or reduce those rules without expanding such batches.
    char *rows = load_targets_for_wallet(wallet_id);
    TargetList old = parse_targets_array(rows);
    if (targets.len > old.len) return error_json("Use at most 10 targets.");
    free(rows);
    free_target_list(&old);
  }
  unsigned int total_basis_points = 0;
  for (size_t i = 0; i < targets.len; i++) {
    double percent = targets.items[i].percent;
    if (!isfinite(percent) || percent < 0.01 || percent > 100 ||
        fabs(percent * 100 - round(percent * 100)) > 0.000001) {
      return error_json("Use percentages from 0.01 to 100 with at most two decimals.");
    }
    if (internal_target(targets.items[i].lnurl)
        ? !strcmp(targets.items[i].lnurl + 7, wallet_id) ||
          !owned_lightning_wallet(targets.items[i].lnurl + 7)
        : !looks_like_lnurl_target(targets.items[i].lnurl)) {
      free(wallet_id);
      free(wallet_name);
      free_target_list(&targets);
      return error_json("Select a different owned Lightning wallet, Lightning Address or LNURL-pay.");
    }
    total_basis_points += (unsigned int)round(percent * 100);
  }

  if (total_basis_points > 10000) {
    free(wallet_id);
    free(wallet_name);
    free_target_list(&targets);
    return error_json("Total split percentage cannot exceed 100.");
  }

  uint64_t now = lnbits_now();
  start_transaction();
  char *existing_json = lnbits_storage_get(SOURCE_TABLE, wallet_id);
  Source existing = parse_source(existing_json ? existing_json : "{}");
  Source source = {
    .id = wallet_id,
    .wallet_id = wallet_id,
    .wallet_name = wallet_name && *wallet_name ? wallet_name : wallet_id,
    .fee_reserve_sat = (int64_t)reserve,
    .service_fee_bps = (uint32_t)service,
    .internal_fee_bps = (uint32_t)internal,
    .max_amount = (int64_t)maximum,
    .enabled = json_bool_value(request_json, "enabled", true),
    .notification_channels = parse_notification_channels(request_json, "notificationChannels"),
    .created_at = existing.created_at ? existing.created_at : now,
    .updated_at = now,
  };
  char *source_json = source_to_json(&source);
  bool saved = lnbits_storage_set(SOURCE_TABLE, source_json);

  char *old_targets_json = load_targets_for_wallet(wallet_id);
  TargetList old_targets = parse_targets_array(old_targets_json);
  for (size_t i = 0; i < targets.len; i++) {
    if (!valid_id(targets.items[i].id) || !target_id_seen(&old_targets, targets.items[i].id)) {
      free(targets.items[i].id);
      targets.items[i].id = lnbits_random_id("target");
    }
    free(targets.items[i].source_wallet_id);
    targets.items[i].source_wallet_id = xstrdup(wallet_id);
    if (!targets.items[i].created_at) {
      targets.items[i].created_at = now;
    }
    targets.items[i].updated_at = now;
    char *target_json = target_to_json(&targets.items[i]);
    saved = saved && lnbits_storage_set(TARGET_TABLE, target_json);
    free(target_json);
  }
  for (size_t i = 0; i < old_targets.len; i++) {
    if (!target_id_seen(&targets, old_targets.items[i].id)) {
      saved = saved && lnbits_storage_delete(TARGET_TABLE, old_targets.items[i].id);
    }
  }

  if (!finish_transaction(saved) || !saved) return error_json("Configuration save failed.");
  char *targets_json = targets_to_json(&targets);
  Buffer data;
  buffer_init(&data);
  buffer_append(&data, "{\"source\":%s,\"targets\":%s}", source_json, targets_json);
  char *response = ok_json(data.data);

  free(source_json);
  free(targets_json);
  free(existing_json);
  free(old_targets_json);
  free_source(&existing);
  free_target_list(&old_targets);
  free_target_list(&targets);
  free(wallet_id);
  if (wallet_name && wallet_name != source.wallet_name) {
    free(wallet_name);
  }
  free(data.data);
  return response;
}

char *delete_source(const char *request_json) {
  char *wallet_id = json_string_value(request_json, "walletId");
  if (!valid_id(wallet_id)) {
    free(wallet_id);
    return error_json("walletId is required.");
  }

  start_transaction();
  bool deleted = true;
  char *targets_json = load_targets_for_wallet(wallet_id);
  TargetList targets = parse_targets_array(targets_json);
  for (size_t i = 0; i < targets.len; i++) {
    deleted = deleted && lnbits_storage_delete(TARGET_TABLE, targets.items[i].id);
  }
  deleted = deleted && lnbits_storage_delete(SOURCE_TABLE, wallet_id);
  if (!finish_transaction(deleted) || !deleted) return error_json("Could not delete configuration.");

  free(wallet_id);
  free(targets_json);
  free_target_list(&targets);
  return ok_json("{\"deleted\":true}");
}

static bool save_split(const char *id, const char *wallet, const char *target,
                       const char *source_hash, const char *recipient, const char *destination,
                       int64_t sats,
                       uint64_t created, const char *status, const char *hash,
                       const char *checking_id, const char *error) {
  Buffer row;
  buffer_init(&row);
  char *address = json_escape(destination);
  char *reason = json_escape(error);
  char *check = json_escape(checking_id);
  char *payment = json_escape(hash);
  buffer_append(&row,
    "{\"id\":\"%s\",\"source_wallet_id\":\"%s\",\"target_id\":\"%s\","
    "\"source_payment_hash\":\"%s\",\"recipient_wallet\":\"%s\","
    "\"destination\":\"%s\",\"amount_sat\":%lld,\"created_at\":%llu,\"status\":\"%s\","
    "\"target_payment_hash\":\"%s\",\"checking_id\":\"%s\",\"error\":\"%s\"}",
    id, wallet, target, source_hash, recipient, address, (long long)sats,
    (unsigned long long)created, status, payment, check, reason);
  bool ok = lnbits_storage_set(SPLIT_TABLE, row.data);
  free(row.data);
  free(address);
  free(reason);
  free(check);
  free(payment);
  return ok;
}

// A permanent claim covers the entire incoming payment, even if the owner
// edits or deletes the configuration between deliveries. Old versions saved
// only individual split rows, so check those before recording a new claim.
static bool claim_receipt(const char *wallet, const char *hash) {
  char *existing = lnbits_storage_get("claims", hash);
  if (existing) {
    free(existing);
    return false;
  }
  Buffer filter;
  buffer_init(&filter);
  buffer_append(&filter,"{\"source_wallet_id\":\"%s\",\"source_payment_hash\":\"%s\"}",wallet,hash);
  char *history = lnbits_storage_get_paginated(SPLIT_TABLE, filter.data, "", "[]", "", false, 1, 0);
  bool fresh = history && !strcmp(history, "[]");
  free(filter.data);
  free(history);
  if (!fresh) return false;
  Buffer claim;
  buffer_init(&claim);
  // An ID-only write uses ON CONFLICT DO NOTHING. A transaction fails
  // if another process already inserted the ID after our initial read.
  buffer_append(&claim, "{\"id\":\"%s\"}", hash);
  bool saved = lnbits_storage_set("claims", claim.data);
  free(claim.data);
  if (!saved) abort();
  return true;
}

// Service fees are separate from the routing reserve. Core does not expose
// the service rate, cap or internal exemption to an invoice-paid event.
// Round the owner's budget up to one msat and never pay a fractional sat.
static bool fits_budget(const Source *source, uint64_t budget, uint64_t sats, bool internal) {
  uint64_t bps = internal ? source->internal_fee_bps : source->service_fee_bps;
  uint64_t available = budget - sats * 1000;
  uint64_t service = (sats / 10) * bps + ((sats % 10) * bps + 9) / 10;
  if (service > available) return false;
  if (internal) return true;
  available -= service;
  // Preserve any larger minimum retained by an existing installation.
  if ((uint64_t)source->fee_reserve_sat > available / 1000) return false;
  lnbits_extension_utils_fee_reserve_request_t request = {.amount_msat = sats * 1000};
  lnbits_extension_utils_fee_reserve_response_t result = {0};
  lnbits_extension_utils_fee_reserve(&request, &result);
  return result.fee_reserve_msat <= available;
}

static uint64_t payout_sats(const Source *source, uint64_t budget, bool internal) {
  // Both charges are monotone in the outgoing amount. Search whole sats so
  // a percentage reserve is computed on the actual payment, not the receipt.
  uint64_t low = 0, high = budget / 1000;
  while (low < high) {
    uint64_t mid = low + (high - low + 1) / 2;
    if (fits_budget(source, budget, mid, internal)) low = mid;
    else high = mid - 1;
  }
  return low;
}

typedef struct {
  const char *id, *wallet, *target, *source_hash, *recipient, *destination;
  const char *status, *hash, *checking;
  uint64_t sats, created;
} Transfer;

static bool read_transfer(const char *row, Transfer *t) {
  if (!row) return false;
  *t = (Transfer){
    .id = json_string_value(row, "id"),
    .wallet = json_string_value(row, "source_wallet_id"),
    .target = json_string_value(row, "target_id"),
    .source_hash = json_string_value(row, "source_payment_hash"),
    .recipient = json_string_value(row, "recipient_wallet"),
    .destination = json_string_value(row, "destination"),
    .status = json_string_value(row, "status"),
    .hash = json_string_value(row, "target_payment_hash"),
    .checking = json_string_value(row, "checking_id"),
    .sats = (uint64_t)json_number_value(row, "amount_sat", 0),
    .created = (uint64_t)json_number_value(row, "created_at", 0)
  };
  return valid_id(t->id) && valid_id(t->wallet) && valid_id(t->target) &&
         valid_id(t->source_hash) && (!*t->recipient || valid_id(t->recipient)) &&
         t->sats && t->sats <= 2100000000000000ULL;
}

static bool write_transfer(const Transfer *t, const char *status, const char *hash,
                           const char *checking, const char *error) {
  return save_split(t->id, t->wallet, t->target, t->source_hash, t->recipient,
                    t->destination, t->sats, t->created, status, hash, checking, error);
}

static bool may_resume(const Transfer *t) {
  if (*t->hash || *t->checking || !lnbits_storage_get("claims", t->source_hash))
    return false;
  char *source = lnbits_storage_get(SOURCE_TABLE, t->wallet);
  char *target = lnbits_storage_get(TARGET_TABLE, t->target);
  if (!source || !target || !json_bool_value(source, "enabled", false) ||
      strcmp(t->wallet, json_string_value(target, "source_wallet_id")) ||
      strcmp(t->destination, json_string_value(target, "lnurl"))) return false;
  double maximum = json_number_value(source, "max_amount", 0);
  if (maximum && t->sats > maximum) return false;
  if (internal_target(t->destination))
    return *t->recipient && !strcmp(t->recipient, t->destination + 7) &&
           strcmp(t->wallet, t->recipient);
  return !*t->recipient && looks_like_lnurl_target(t->destination);
}

static char *payment_memo(const Transfer *t) {
  Buffer memo;
  buffer_init(&memo);
  buffer_append(&memo, "PaySplit transfer %s", t->id);
  return memo.data;
}

// Both operations only prepare an invoice. A timeout here leaves an unsent
// transfer. The signed invoice is checked before reserving its hash.
static char *prepare_invoice(const Transfer *t, char **hash) {
  char *bolt11;
  const char *expected = NULL;
  if (*t->recipient) {
    lnbits_extension_host_create_invoice_public_request_t request = {.amount = (double)t->sats};
    lnbits_extension_host_invoice_t invoice = {0};
    paysplit_string_dup(&request.source_id, t->id);
    paysplit_string_dup(&request.currency, "sat");
    paysplit_string_dup(&request.memo, "PaySplit transfer");
    lnbits_extension_host_create_invoice_public(&request, &invoice);
    expected = copy_paysplit_string(&invoice.payment_hash);
    bolt11 = copy_paysplit_string(&invoice.payment_request);
    lnbits_extension_host_create_invoice_public_request_free(&request);
    lnbits_extension_host_invoice_free(&invoice);
  } else {
    lnbits_extension_host_pay_lnurl_request_t request = {
      .amount = (double)t->sats, .fetch_only = true, .max_sat = {true, t->sats}
    };
    lnbits_extension_host_pay_invoice_response_t result = {0};
    paysplit_string_dup(&request.wallet_id, t->wallet);
    paysplit_string_dup(&request.lnurl, t->destination);
    paysplit_string_dup(&request.currency, "sat");
    paysplit_string_dup(&request.description, "PaySplit transfer");
    lnbits_extension_host_pay_lnurl(&request, &result);
    if (!result.ok || !result.payment_request.is_some) return NULL;
    bolt11 = copy_optional_paysplit_string(&result.payment_request);
    lnbits_extension_host_pay_lnurl_request_free(&request);
    lnbits_extension_host_pay_invoice_response_free(&result);
  }
  lnbits_extension_utils_lightning_invoice_t request = {0};
  lnbits_extension_utils_lightning_decoded_t decoded = {0};
  paysplit_string_dup(&request.bolt11, bolt11);
  lnbits_extension_utils_lightning_decode_invoice(&request, &decoded);
  *hash = copy_optional_paysplit_string(&decoded.payment_hash);
  bool valid = decoded.valid && decoded.amount_msat.is_some &&
               decoded.amount_msat.val == t->sats * 1000 && valid_id(*hash) &&
               (!expected || !strcmp(expected, *hash));
  lnbits_extension_utils_lightning_invoice_free(&request);
  lnbits_extension_utils_lightning_decoded_free(&decoded);
  return valid ? bolt11 : NULL;
}

static const char *dispatch(const Transfer *t) {
  char *hash = NULL;
  char *bolt11 = prepare_invoice(t, &hash);
  if (!bolt11) return "unsent";

  // Initial delivery and recovery use the same dispatch boundary. Check
  // the persisted state under the owner lock. Do not spend on a lost commit.
  start_transaction();
  char *row = lnbits_storage_get(SPLIT_TABLE, t->id);
  bool ready = row && !strcmp(json_string_value(row, "status"), "unsent") &&
               !*json_string_value(row, "target_payment_hash") &&
               !*json_string_value(row, "checking_id") &&
               write_transfer(t, "reserved", hash, "", "");
  if (!finish_transaction(ready) || !ready) return NULL;

  lnbits_extension_host_pay_invoice_request_t pay = {.max_sat = {true, t->sats}};
  lnbits_extension_host_pay_invoice_response_t result = {0};
  paysplit_string_dup(&pay.wallet_id, t->wallet);
  paysplit_string_dup(&pay.payment_request, bolt11);
  paysplit_string_dup(&pay.description, payment_memo(t));
  lnbits_extension_host_pay_invoice(&pay, &result);
  lnbits_extension_host_pay_invoice_request_free(&pay);
  char *status = copy_optional_paysplit_string(&result.status);
  char *checking = copy_optional_paysplit_string(&result.checking_id);
  bool matches = !strcmp(hash, copy_optional_paysplit_string(&result.payment_hash)) &&
                 result.amount_msat == t->sats * 1000;
  const char *outcome = "unconfirmed";
  if (matches && result.ok && result.success && !result.pending && !strcmp(status, "success"))
    outcome = "success";
  else if (matches && result.ok && result.pending && !result.success && !strcmp(status, "pending"))
    outcome = "pending";
  else if (matches && !result.pending && !result.success &&
           (!strcmp(status, "failed") || !strcmp(status, "fail")))
    outcome = "failed";
  // A generic host error cannot prove that the payment failed.
  bool saved = write_transfer(t, outcome, hash, matches ? checking : "",
                              matches ? "" : "Verify the debit in wallet history.");
  lnbits_extension_host_pay_invoice_response_free(&result);
  return saved ? outcome : NULL;
}

// A refresh by hash returns an unsigned amount. Require matching evidence
// of an outgoing PaySplit transfer before relying on a hash alone.
static bool has_debit(const Transfer *t) {
  lnbits_extension_host_list_payments_request_t query = {.limit = {true, 100}};
  paysplit_string_dup(&query.wallet_id, t->wallet);
  query.direction.is_some = query.tag.is_some = true;
  paysplit_string_dup(&query.direction.val, "outgoing");
  paysplit_string_dup(&query.tag.val, EXT_ID);
  if (t->created && t->created <= UINT32_MAX) {
    query.from.is_some = true;
    query.from.val = (uint32_t)t->created;
  }
  char *memo = payment_memo(t);
  for (size_t page = 0; page < 10; page++) {
    lnbits_extension_host_list_payments_response_t result = {0};
    lnbits_extension_host_list_payments(&query, &result);
    for (size_t i = 0; i < result.items.len; i++) {
      lnbits_extension_host_wallet_payment_summary_t *item = &result.items.ptr[i];
      if (!strcmp(t->hash, copy_paysplit_string(&item->payment_hash)) &&
          !strcmp(memo, copy_optional_paysplit_string(&item->memo)) &&
          !strcmp(EXT_ID, copy_optional_paysplit_string(&item->tag)) &&
          item->amount_msat == -(int64_t)t->sats * 1000 &&
          item->timestamp >= t->created) return true;
    }
    if (!result.next_cursor.is_some) break;
    query.cursor.is_some = true;
    paysplit_string_dup(&query.cursor.val, copy_optional_paysplit_string(&result.next_cursor));
    lnbits_extension_host_list_payments_response_free(&result);
  }
  return false;
}

static char *refresh_split(const char *json) {
  char *id = json_string_value(json, "splitId");
  Transfer t;
  if (!valid_id(id) || !read_transfer(lnbits_storage_get(SPLIT_TABLE, id), &t))
    return error_json("Unknown transfer.");
  if (!*t.hash || (strcmp(t.status, "pending") && strcmp(t.status, "reserved") &&
                   strcmp(t.status, "unconfirmed")))
    return error_json("No verifiable payment.");
  if (!*t.checking && !has_debit(&t))
    return error_json("No matching outgoing PaySplit debit found. Keep this share reserved and review wallet history.");
  lnbits_extension_host_refresh_request_t req = {0};
  lnbits_extension_host_refresh_response_t result = {0};
  paysplit_string_dup(&req.wallet_id, t.wallet);
  paysplit_string_dup(&req.checking_id, *t.checking ? t.checking : t.hash);
  lnbits_extension_host_refresh_payment(&req, &result);
  char *checking = copy_paysplit_string(&result.checking_id);
  if (!*checking || (*t.checking && strcmp(t.checking, checking)) ||
      strcmp(t.hash, copy_paysplit_string(&result.payment_hash)) ||
      result.amount_msat != t.sats * 1000)
    return error_json("Payment identity mismatch.");
  const char *next = result.pending ? "pending" : result.success ? "success" : "failed";
  if ((result.pending && result.success) || strcmp(next, copy_paysplit_string(&result.status)))
    return error_json("Inconsistent payment status.");
  if (!write_transfer(&t, next, t.hash, checking, ""))
    return error_json("Could not save payment status.");
  return ok_json(result.pending ? "{\"status\":\"pending\"}" :
                 result.success ? "{\"status\":\"success\"}" : "{\"status\":\"failed\"}");
}

void exports_paysplit_refresh_split(paysplit_string_t *input, paysplit_string_t *ret) {
  paysplit_return_string(ret, refresh_split(paysplit_string_to_c(input)));
}

// Only a user schedule or event can spend under background grants. A route
// must never substitute wallet.pay_invoice or accept a caller's payment data.
static bool ensure_schedule(void) {
  lnbits_extension_scheduler_query_t query = {.limit = 1};
  lnbits_extension_scheduler_page_t page = {0};
  paysplit_string_dup(&query.scope, "user");
  lnbits_extension_scheduler_list_schedules(&query, &page);
  char *jobs = copy_paysplit_string(&page.schedules_json);
  const char *first = strchr(jobs, '{');
  if (first) return !strcmp(json_string_value(first, "handler"), "resume-queued") &&
                    json_bool_value(first, "enabled", false);

  lnbits_extension_scheduler_settings_t settings = {.enabled = true};
  lnbits_extension_scheduler_job_t job = {0};
  paysplit_string_dup(&settings.scope, "user");
  paysplit_string_dup(&settings.handler, "resume-queued");
  paysplit_string_dup(&settings.cron_expression, "* * * * *");
  paysplit_string_dup(&settings.timezone, "UTC");
  paysplit_string_dup(&settings.payload_json, "{}");
  lnbits_extension_scheduler_set_schedule(&settings, &job);
  return json_bool_value(copy_paysplit_string(&job.schedule_json), "enabled", false);
}

static char *resume_split(const char *json) {
  char *id = json_string_value(json, "splitId");
  bool cancel = json_bool_value(json, "cancel", false);
  Transfer t;
  if (!valid_id(id) || !read_transfer(lnbits_storage_get(SPLIT_TABLE, id), &t) ||
      strcmp(t.status, cancel ? "queued" : "unsent"))
    return error_json("Only untouched transfers can be queued or cancelled.");
  if (!cancel && (!may_resume(&t) || !owned_lightning_wallet(t.wallet)))
    return error_json("Review the original wallet, recipient and active configuration.");
  if (!cancel && !ensure_schedule())
    return error_json("The recovery schedule is paused. Review it in LNbits.");

  start_transaction();
  char *row = lnbits_storage_get(SPLIT_TABLE, id);
  bool saved = row && !strcmp(t.status, json_string_value(row, "status")) &&
               write_transfer(&t, cancel ? "unsent" : "queued", "", "", "");
  if (!finish_transaction(saved) || !saved) return error_json("Transfer changed. Reload the wallet.");
  return ok_json(cancel ? "{\"status\":\"unsent\"}" : "{\"status\":\"queued\"}");
}

static char *resume_queued(void) {
  // Consume one explicit authorization before preparing a new invoice.
  // Even an interrupted preparation requires a fresh click to queue it again.
  start_transaction();
  char *rows = lnbits_storage_get_paginated(SPLIT_TABLE, "{\"status\":\"queued\"}",
                                            "", "[]", "created_at", false, 1, 0);
  Transfer t;
  if (!rows || !read_transfer(strchr(rows, '{'), &t) || strcmp(t.status, "queued")) {
    finish_transaction(false);
    return ok_json("{}");
  }
  bool eligible = may_resume(&t);
  bool saved = write_transfer(&t, "unsent", "", "", "");
  if (!finish_transaction(saved) || !saved) return error_json("Could not dequeue transfer.");
  if (!eligible) return error_json("Split configuration changed.");
  if (!dispatch(&t)) return error_json("Transfer interrupted. Review the wallet.");
  return ok_json("{}");
}

void exports_paysplit_resume_split(paysplit_string_t *input, paysplit_string_t *ret) {
  paysplit_return_string(ret, resume_split(paysplit_string_to_c(input)));
}

void exports_paysplit_resume_queued(paysplit_string_t *input, paysplit_string_t *ret) {
  (void)input;
  paysplit_return_string(ret, resume_queued());
}

char *record_payment(const char *event_json) {
  char *wallet_id = json_string_value(event_json, "walletId");
  char *payment_hash = json_string_value(event_json, "paymentHash");
  if (!valid_id(wallet_id) || !valid_id(payment_hash) ||
      strcmp(json_string_value(event_json, "status"), "success") ||
      json_bool_value(event_json, "pending", true))
    return ok_json("{\"skipped\":\"invalid or unsettled receipt\"}");
  const char *extra = json_field(event_json, "extra");
  if (!strcmp(json_string_value(event_json, "extension"), EXT_ID) ||
      !strcmp(json_string_value(event_json, "tag"), EXT_ID) ||
      json_bool_value(extra, "splitted", false) ||
      json_bool_value(extra, "background_payment", false) ||
      json_bool_value(event_json, "splitted", false) ||
      json_bool_value(event_json, "background_payment", false))
    return ok_json("{\"skipped\":\"split payment\"}");
  // The host serializes integer msats. Avoid rounding up near a whole-sat
  // boundary above the exact range of IEEE-754 doubles.
  const char *amount = json_field(event_json, "amount_msat");
  if (!amount) amount = json_field(event_json, "amountMsat");
  if (!amount) amount = json_field(event_json, "amount");
  if (!amount || !isdigit((unsigned char)*amount))
    return ok_json("{\"skipped\":\"invalid amount\"}");
  char *end = NULL;
  uint64_t amount_msat = strtoull(amount, &end, 10);
  if (!strchr(",}", *skip_ws(end)) || amount_msat > 2100000000000000000ULL)
    return error_json("Invalid amount.");
  int64_t amount_sat = (int64_t)(amount_msat / 1000);
  if (amount_sat <= 0) {
    free(wallet_id);
    free(payment_hash);
    return ok_json("{\"skipped\":\"non-positive amount\"}");
  }

  start_transaction();
  char *source_json = lnbits_storage_get(SOURCE_TABLE, wallet_id);
  if (!source_json) {
    finish_transaction(false);
    free(wallet_id);
    free(payment_hash);
    return ok_json("{\"skipped\":\"source not configured\"}");
  }
  Source source = parse_source(source_json);
  if (!source.enabled) {
    finish_transaction(false);
    free(wallet_id);
    free(payment_hash);
    free(source_json);
    free_source(&source);
    return ok_json("{\"skipped\":\"source disabled\"}");
  }
  if (source.max_amount > 0 && amount_msat > (uint64_t)source.max_amount * 1000) {
    finish_transaction(false);
    free(wallet_id);
    free(payment_hash);
    free(source_json);
    free_source(&source);
    return ok_json("{\"skipped\":\"amount above configured maximum\"}");
  }

  char *targets_json = load_targets_for_wallet(wallet_id);
  TargetList targets = parse_targets_array(targets_json);
  double total = 0;
  for (size_t i = 0; i < targets.len; i++) {
    Target *t = &targets.items[i];
    total += t->percent;
    if (!isfinite(total) || total > 100.0000001 || t->percent <= 0 ||
        !valid_id(t->id) || source.fee_reserve_sat < 0 ||
        (internal_target(t->lnurl) && (!valid_id(t->lnurl+7) || !strcmp(t->lnurl+7, wallet_id)))) {
      finish_transaction(false);
      return error_json("Invalid saved split configuration.");
    }
  }
  if (!claim_receipt(wallet_id, payment_hash)) {
    finish_transaction(false);
    return ok_json("{\"skipped\":\"already claimed\"}");
  }
  // Commit the entire plan with the claim. A trap leaves a visible boundary
  // between ambiguous sends (reserved) and untouched destinations (unsent).
  uint64_t now = lnbits_now();
  Transfer *plan = calloc(targets.len, sizeof(Transfer));
  if (targets.len && !plan) abort();
  for (size_t i = 0; i < targets.len; i++) {
    Target *t = &targets.items[i];
    bool internal = internal_target(t->lnurl);
    uint64_t bps = (uint64_t)round(t->percent * 100);
    uint64_t budget = (amount_msat / 10000) * bps + (amount_msat % 10000) * bps / 10000;
    uint64_t share = payout_sats(&source, budget, internal);
    if (!share) continue;
    plan[i] = (Transfer){
      .id = lnbits_random_id("split"), .wallet = wallet_id, .target = t->id,
      .source_hash = payment_hash, .recipient = internal ? t->lnurl + 7 : "",
      .destination = t->lnurl, .sats = share, .created = now, .status = "unsent"
    };
    if (!write_transfer(&plan[i], "unsent", "", "", "")) {
      finish_transaction(false);
      return error_json("Could not record the full transfer plan.");
    }
  }
  if (!finish_transaction(true)) return error_json("Could not reserve payment.");

  uint32_t sent = 0;
  uint32_t failed = 0;
  uint32_t pending = 0;
  uint32_t unsent = 0;
  Buffer notification;
  buffer_init(&notification);
  buffer_append(&notification, "Received amount: %lld sats", (long long)amount_sat);

  for (size_t i = 0; i < targets.len; i++) {
    if (!plan[i].id) continue;
    // Preparation and dispatch each use one wallet call. Preserve untouched
    // recipients in legacy batches when the default budget would be exceeded.
    uint32_t ordinal = sent + pending + failed + unsent + 1;
    const char *outcome = ordinal <= EVENT_TRANSFERS ? dispatch(&plan[i]) : "unsent";
    if (!outcome) return error_json("Transfer interrupted. Review the wallet.");
    const char *label = targets.items[i].alias && *targets.items[i].alias ?
      targets.items[i].alias : targets.items[i].lnurl;
    buffer_append(
      &notification,
      "\nSplit %u: %s %lld sats. %s",
      ordinal,
      label,
      (long long)plan[i].sats,
      !strcmp(outcome, "failed") ? "fail" : outcome);
    if (!strcmp(outcome, "success")) sent++;
    else if (!strcmp(outcome, "failed")) failed++;
    else if (!strcmp(outcome, "unsent")) unsent++;
    else pending++;
  }

  free(plan);
  send_payment_notifications(notification.data, source.notification_channels);
  free(notification.data);

  Buffer data;
  buffer_init(&data);
  buffer_append(&data, "{\"sent\":%u,\"failed\":%u,\"pending\":%u", sent, failed, pending);
  if (unsent) buffer_append(&data, ",\"unsent\":%u", unsent);
  buffer_append(&data, "}");
  char *response = ok_json(data.data);
  free(data.data);
  free(wallet_id);
  free(payment_hash);
  free(source_json);
  free(targets_json);
  free_source(&source);
  free_target_list(&targets);
  return response;
}

void exports_paysplit_list_wallets(
  paysplit_string_t *request_json, paysplit_string_t *ret
) {
  char *request = paysplit_string_to_c(request_json);
  char *response = list_wallets(request);
  free(request);
  paysplit_return_string(ret, response);
}

void exports_paysplit_get_source(
  paysplit_string_t *request_json, paysplit_string_t *ret
) {
  char *request = paysplit_string_to_c(request_json);
  char *response = get_source(request);
  free(request);
  paysplit_return_string(ret, response);
}

void exports_paysplit_save_source(
  paysplit_string_t *request_json, paysplit_string_t *ret
) {
  char *request = paysplit_string_to_c(request_json);
  char *response = save_source(request);
  free(request);
  paysplit_return_string(ret, response);
}

void exports_paysplit_delete_source(
  paysplit_string_t *request_json, paysplit_string_t *ret
) {
  char *request = paysplit_string_to_c(request_json);
  char *response = delete_source(request);
  free(request);
  paysplit_return_string(ret, response);
}

void exports_paysplit_record_payment(
  paysplit_string_t *event_json, paysplit_string_t *ret
) {
  char *event = paysplit_string_to_c(event_json);
  char *response = record_payment(event);
  free(event);
  paysplit_return_string(ret, response);
}
