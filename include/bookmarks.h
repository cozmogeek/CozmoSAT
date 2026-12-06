#pragma once

#include <cstddef>
#include <cstdint>

namespace bookmarks {

static constexpr int kMax = 25;
static constexpr int kNameMax = 24;

struct Item {
  char name[kNameMax + 1];
  float az;
  float el;
};

void begin();
int count();
bool get(int index, Item& out);
// Returns new index, or -1 on full / bad name / bad pose.
int add(const char* name, float az, float el);
bool update(int index, const char* name, float az, float el);
bool remove(int index);
bool writeListJson(char* buf, size_t cap);

}  // namespace bookmarks
