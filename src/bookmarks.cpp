#include "bookmarks.h"

#include <Arduino.h>
#include <Preferences.h>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "log_buffer.h"

namespace bookmarks {
namespace {

static constexpr const char kNs[] = "bmarks";
static Item g_items[kMax];
static int g_count = 0;
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

static void copyName(char* dest, const char* src) {
  size_t o = 0;
  if (src) {
    for (const char* p = src; *p && o < static_cast<size_t>(kNameMax); ++p) {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (c < 32 || c == '"' || c == '\\' || c >= 127) continue;
      dest[o++] = static_cast<char>(c);
    }
  }
  while (o > 0 && dest[o - 1] == ' ') o--;
  dest[o] = '\0';
}

static bool poseOk(float az, float el) {
  return az >= kAzUserMinDeg && az <= kAzUserMaxDeg && el >= kElUserMinDeg && el <= kElUserMaxDeg;
}

static void persist() {
  Preferences prefs;
  if (!prefs.begin(kNs, false)) return;
  prefs.putUChar("n", static_cast<uint8_t>(g_count));
  prefs.putBytes("blob", g_items, sizeof(g_items));
  prefs.end();
}

}  // namespace

void begin() {
  memset(g_items, 0, sizeof(g_items));
  g_count = 0;
  Preferences prefs;
  if (!prefs.begin(kNs, true)) return;
  int n = static_cast<int>(prefs.getUChar("n", 0));
  if (n < 0) n = 0;
  if (n > kMax) n = kMax;
  prefs.getBytes("blob", g_items, sizeof(g_items));
  prefs.end();
  for (int i = 0; i < n; ++i) {
    g_items[i].name[kNameMax] = '\0';
    if (g_items[i].name[0] == '\0' || !poseOk(g_items[i].az, g_items[i].el)) {
      // Drop corrupt trailing slots.
      n = i;
      break;
    }
  }
  g_count = n;
  logbuf::printf("bookmarks: loaded %d\n", g_count);
}

int count() { return g_count; }

bool get(int index, Item& out) {
  if (index < 0 || index >= g_count) return false;
  portENTER_CRITICAL(&g_mux);
  out = g_items[index];
  portEXIT_CRITICAL(&g_mux);
  return true;
}

int add(const char* name, float az, float el) {
  Item item{};
  copyName(item.name, name);
  item.az = az;
  item.el = el;
  if (item.name[0] == '\0' || !poseOk(az, el)) return -1;
  portENTER_CRITICAL(&g_mux);
  if (g_count >= kMax) {
    portEXIT_CRITICAL(&g_mux);
    return -1;
  }
  const int id = g_count;
  g_items[id] = item;
  g_count++;
  portEXIT_CRITICAL(&g_mux);
  persist();
  return id;
}

bool update(int index, const char* name, float az, float el) {
  Item item{};
  copyName(item.name, name);
  item.az = az;
  item.el = el;
  if (item.name[0] == '\0' || !poseOk(az, el)) return false;
  portENTER_CRITICAL(&g_mux);
  if (index < 0 || index >= g_count) {
    portEXIT_CRITICAL(&g_mux);
    return false;
  }
  g_items[index] = item;
  portEXIT_CRITICAL(&g_mux);
  persist();
  return true;
}

bool remove(int index) {
  portENTER_CRITICAL(&g_mux);
  if (index < 0 || index >= g_count) {
    portEXIT_CRITICAL(&g_mux);
    return false;
  }
  for (int i = index; i < g_count - 1; ++i) g_items[i] = g_items[i + 1];
  g_count--;
  memset(&g_items[g_count], 0, sizeof(Item));
  portEXIT_CRITICAL(&g_mux);
  persist();
  return true;
}

bool writeListJson(char* buf, size_t cap) {
  if (!buf || cap < 40) return false;
  Item snap[kMax];
  int n = 0;
  portENTER_CRITICAL(&g_mux);
  n = g_count;
  for (int i = 0; i < n; ++i) snap[i] = g_items[i];
  portEXIT_CRITICAL(&g_mux);

  int used = snprintf(buf, cap, "{\"ok\":true,\"max\":%d,\"bookmarks\":[", kMax);
  if (used < 0 || static_cast<size_t>(used) >= cap) return false;
  for (int i = 0; i < n; ++i) {
    const int w = snprintf(buf + used, cap - static_cast<size_t>(used),
                           "%s{\"id\":%d,\"name\":\"%s\",\"az\":%.2f,\"el\":%.2f}", i ? "," : "", i,
                           snap[i].name, static_cast<double>(snap[i].az), static_cast<double>(snap[i].el));
    if (w < 0 || static_cast<size_t>(used + w) >= cap) return false;
    used += w;
  }
  const int w = snprintf(buf + used, cap - static_cast<size_t>(used), "]}\n");
  return w >= 0 && static_cast<size_t>(used + w) < cap;
}

}  // namespace bookmarks
