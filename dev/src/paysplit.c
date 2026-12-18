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
#define NOTIFY_EMAIL 1
#define NOTIFY_NOSTR 2
#define NOTIFY_TELEGRAM 4

typedef struct {
  char *id;
  char *wallet_id;
  char *wallet_name;
  int64_t max_amount;
  int64_t fee_reserve_sat;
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

LnbitsPayResponse lnbits_pay_lnurl(
  const char *wallet_id,
  const char *lnurl,
  double amount,
  const char *currency,
  const char *comment,
  const char *description,
  uint64_t max_sat,
  const char *extra_json
) {
  (void)extra_json;
  lnbits_extension_host_pay_lnurl_request_t request = {0};
  lnbits_extension_host_pay_invoice_response_t response = {0};
  paysplit_string_dup(&request.wallet_id, wallet_id);
  paysplit_string_dup(&request.lnurl, lnurl);
  request.amount = amount;
  paysplit_string_dup(&request.currency, currency);
  request.comment.is_some = comment && *comment;
  if (request.comment.is_some) {
    paysplit_string_dup(&request.comment.val, comment);
  }
  paysplit_string_dup(&request.description, description);
  request.max_sat.is_some = max_sat > 0;
  request.max_sat.val = max_sat;
  request.extra.ptr = NULL;
  request.extra.len = 0;
  lnbits_extension_host_pay_lnurl(&request, &response);
  lnbits_extension_host_pay_lnurl_request_free(&request);

  LnbitsPayResponse pay_response = {
    .ok = response.ok,
    .error = copy_optional_paysplit_string(&response.error),
    .checking_id = copy_optional_paysplit_string(&response.checking_id),
    .payment_hash = copy_optional_paysplit_string(&response.payment_hash),
    .status = copy_optional_paysplit_string(&response.status),
    .amount_msat = response.amount_msat,
    .fee_msat = response.fee_msat,
    .pending = response.pending,
    .success = response.success,
  };
  lnbits_extension_host_pay_invoice_response_free(&response);
  return pay_response;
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
    "\"max_amount\":%lld,\"fee_reserve_sat\":%lld,\"enabled\":%s,\"created_at\":%llu,\"updated_at\":%llu,"
    "\"notification_channels\":[",
    id,
    wallet_id,
    wallet_name,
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
  char *recent = lnbits_storage_get_paginated(SPLIT_TABLE, filters.data, "", "[]", "created_at", true, 50, 0);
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
  unsigned int wallet_calls = 0;
  unsigned int total_basis_points = 0;
  for (size_t i = 0; i < targets.len; i++) {
    // Default LNbits event budget. Internal sends also create an invoice.
    wallet_calls += internal_target(targets.items[i].lnurl) ? 2 : 1;
    if (wallet_calls > 20) return error_json("Too many targets for the wallet call budget.");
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

static LnbitsPayResponse pay_internal(const char *wallet, const char *id, uint64_t sats) {
  lnbits_extension_host_create_invoice_public_request_t invoice_request = {0};
  lnbits_extension_host_invoice_t invoice = {0};
  paysplit_string_dup(&invoice_request.source_id, id);
  invoice_request.amount = (double)sats;
  paysplit_string_dup(&invoice_request.currency, "sat");
  paysplit_string_dup(&invoice_request.memo, "PaySplit transfer");
  lnbits_extension_host_create_invoice_public(&invoice_request, &invoice);
  lnbits_extension_host_create_invoice_public_request_free(&invoice_request);

  lnbits_extension_host_pay_invoice_request_t pay = {0};
  lnbits_extension_host_pay_invoice_response_t result = {0};
  paysplit_string_dup(&pay.wallet_id, wallet);
  paysplit_string_dup(&pay.description, "PaySplit transfer");
  pay.max_sat.is_some = true;
  pay.max_sat.val = sats;
  pay.payment_request = invoice.payment_request;
  lnbits_extension_host_pay_invoice(&pay, &result);
  lnbits_extension_host_pay_invoice_request_free(&pay);
  LnbitsPayResponse out = {
    .ok = result.ok, .amount_msat = result.amount_msat,
    .pending = result.pending, .success = result.success,
    .payment_hash = copy_optional_paysplit_string(&result.payment_hash),
    .checking_id = copy_optional_paysplit_string(&result.checking_id),
    .status = copy_optional_paysplit_string(&result.status),
    .error = copy_optional_paysplit_string(&result.error)
  };
  if (out.ok && (invoice.payment_hash.len != strlen(out.payment_hash) ||
      memcmp(invoice.payment_hash.ptr, out.payment_hash, invoice.payment_hash.len))) abort();
  paysplit_string_free(&invoice.payment_hash);
  lnbits_extension_host_pay_invoice_response_free(&result);
  return out;
}

static char *refresh_split(const char *json) {
  char *id = json_string_value(json, "splitId");
  char *row = valid_id(id) ? lnbits_storage_get(SPLIT_TABLE, id) : NULL;
  if (!row) return error_json("Unknown transfer.");
  char *wallet = json_string_value(row, "source_wallet_id");
  char *checking = json_string_value(row, "checking_id");
  char *hash = json_string_value(row, "target_payment_hash");
  char *status = json_string_value(row, "status");
  int64_t sats = (int64_t)json_number_value(row, "amount_sat", 0);
  if (!valid_id(wallet) || !*checking || !*hash || sats <= 0 ||
      strcmp(status, "pending")) return error_json("No verifiable pending payment.");

  lnbits_extension_host_refresh_request_t req = {0};
  lnbits_extension_host_refresh_response_t result = {0};
  paysplit_string_dup(&req.wallet_id, wallet);
  paysplit_string_dup(&req.checking_id, checking);
  lnbits_extension_host_refresh_payment(&req, &result);
  if (strcmp(checking, copy_paysplit_string(&result.checking_id)) ||
      strcmp(hash, copy_paysplit_string(&result.payment_hash)) ||
      result.amount_msat != (uint64_t)sats * 1000)
    return error_json("Payment identity mismatch.");
  if (result.pending) return ok_json("{\"status\":\"pending\"}");
  char *next = copy_paysplit_string(&result.status);
  if (strcmp(next, result.success ? "success" : "failed"))
    return error_json("Payment is not final.");
  char *source_hash = json_string_value(row, "source_payment_hash");
  char *target = json_string_value(row, "target_id");
  char *recipient = json_string_value(row, "recipient_wallet");
  if (!valid_id(source_hash) || !valid_id(target) || (*recipient && !valid_id(recipient)) ||
      !save_split(id, wallet, target, source_hash, recipient, json_string_value(row, "destination"), sats,
        (uint64_t)json_number_value(row, "created_at", 0), next, hash, checking, ""))
    return error_json("Could not save payment status.");
  return ok_json(result.success ? "{\"status\":\"success\"}" : "{\"status\":\"failed\"}");
}

void exports_paysplit_refresh_split(paysplit_string_t *input, paysplit_string_t *ret) {
  paysplit_return_string(ret, refresh_split(paysplit_string_to_c(input)));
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
  double amount_msat = json_number_value(event_json, "amount_msat", 0);
  if (amount_msat <= 0) {
    amount_msat = json_number_value(event_json, "amountMsat", 0);
  }
  if (amount_msat <= 0) {
    amount_msat = json_number_value(event_json, "amount", 0);
  }
  if (!isfinite(amount_msat) || amount_msat > 2.1e18) return error_json("Invalid amount.");
  int64_t amount_sat = (int64_t)floor(amount_msat / 1000.0);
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
  if (source.max_amount > 0 && amount_sat > source.max_amount) {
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
  typedef struct { char *id; int64_t sats; } Transfer;
  Transfer *plan = calloc(targets.len, sizeof(Transfer));
  if (targets.len && !plan) abort();
  for (size_t i = 0; i < targets.len; i++) {
    Target *t = &targets.items[i];
    bool internal = internal_target(t->lnurl);
    uint64_t bps = (uint64_t)round(t->percent * 100);
    int64_t share = (amount_sat / 10000) * bps + (amount_sat % 10000) * bps / 10000;
    if (!internal) share -= source.fee_reserve_sat;
    if (share <= 0) continue;
    plan[i] = (Transfer){lnbits_random_id("split"), share};
    if (!save_split(plan[i].id, wallet_id, t->id, payment_hash,
                    internal ? t->lnurl + 7 : "", t->lnurl, share,
                    now, "unsent", "", "", "")) {
      finish_transaction(false);
      return error_json("Could not record the full transfer plan.");
    }
  }
  if (!finish_transaction(true)) return error_json("Could not reserve payment.");

  uint32_t sent = 0;
  uint32_t failed = 0;
  uint32_t pending = 0;
  Buffer notification;
  buffer_init(&notification);
  buffer_append(&notification, "Received amount: %lld sats", (long long)amount_sat);

  for (size_t i = 0; i < targets.len; i++) {
    if (!plan[i].id) continue;
    int64_t split_sat = plan[i].sats;
    Target *t = &targets.items[i];
    bool internal = internal_target(t->lnurl);
    const char *recipient = internal ? t->lnurl + 7 : "";
    char *split_id = plan[i].id;
    if (!save_split(split_id, wallet_id, t->id, payment_hash, recipient, t->lnurl, split_sat,
                    now, "reserved", "", "", ""))
      return error_json("Could not reserve transfer.");
    LnbitsPayResponse pay_response = internal
      ? pay_internal(wallet_id, split_id, (uint64_t)split_sat)
      : lnbits_pay_lnurl(wallet_id, t->lnurl, (double)split_sat, "sat", NULL,
                         "PaySplit split payment", (uint64_t)split_sat, NULL);
    if (pay_response.ok && pay_response.amount_msat != (uint64_t)split_sat * 1000)
      return error_json("Unexpected transfer amount. Review the wallet.");
    bool confirmed = pay_response.ok && pay_response.success && !pay_response.pending &&
                     !strcmp(pay_response.status, "success") && *pay_response.payment_hash;
    bool rejected = !pay_response.pending && !pay_response.success &&
                    (!strcmp(pay_response.status, "fail") || !strcmp(pay_response.status, "failed"));
    const char *outcome = confirmed ? "success" : rejected ? "fail" :
      pay_response.pending ? "pending" : "unconfirmed";
    const char *label = targets.items[i].alias && *targets.items[i].alias ?
      targets.items[i].alias : targets.items[i].lnurl;
    buffer_append(
      &notification,
      "\nSplit %u: %s %lld sats. %s",
      sent + pending + failed + 1,
      label,
      (long long)split_sat,
      outcome);
    if (!save_split(split_id, wallet_id, t->id, payment_hash, recipient, t->lnurl, split_sat, now,
                    !strcmp(outcome, "fail") ? "failed" : outcome,
                    pay_response.payment_hash, pay_response.checking_id, pay_response.error))
      return error_json("Could not record transfer. Review the wallet.");

    if (confirmed) {
      sent++;
    } else if (!rejected) {
      pending++;
    } else {
      failed++;
    }

    free(split_id);
    free(pay_response.error);
    free(pay_response.checking_id);
    free(pay_response.payment_hash);
    free(pay_response.status);
  }

  free(plan);
  send_payment_notifications(notification.data, source.notification_channels);
  free(notification.data);

  Buffer data;
  buffer_init(&data);
  buffer_append(&data, "{\"sent\":%u,\"failed\":%u,\"pending\":%u}", sent, failed, pending);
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
