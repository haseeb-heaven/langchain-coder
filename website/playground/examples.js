/* Preloaded C+ examples for the playground (copied from examples/). */
window.CPLUS_EXAMPLES = [
  {
    "id": "hello",
    "name": "Hello World (string)",
    "code": "/* C+ STL side by side: string\n *\n * C++:\n *   string greeting = \"Hello\";\n *   greeting.append(\", world\");\n *   size_t word_position = greeting.find(\"world\");\n *\n * C+: the literal C+ template adds arena storage. Segmented growth keeps\n * existing character addresses stable and uses no process heap.\n *   string<arena> greeting = \"Hello\";\n *   greeting.append(\", world\");\n *\n * Expected stdout (exact):\n *   TEXT Hello, world SIZE 12\n *   SAME true FIND 7\n */\n#include \"stdlib/ctl/string.hp\"\n\nint main(void) {\n    string<arena> greeting = \"Hello\";\n    greeting.append(\", world\");\n    size_t text_size = greeting.size();\n    bool same_text = greeting.compare(\"Hello, world\");\n    long word_position = greeting.find(\"world\");\n    println(\"TEXT\", greeting.c_str(), \"SIZE\", text_size);\n    println(\"SAME\", same_text, \"FIND\", word_position);\n\n    string<arena> growing = \"A\";\n    const char *anchor = growing.c_str();\n    size_t i = 0u;\n    while (i < 64u) {\n        growing.push('B');\n        ++i;\n    }\n    return anchor == growing.c_str() ? 0 : 1;\n}",
    "source": "examples/cplus_stl/string.cp"
  },
  {
    "id": "array",
    "name": "Array (fixed, stack)",
    "code": "/* C+ STL side by side: array\n *\n * C++:\n *   array<int, 3> readings = {10, 20, 30};\n *   int middle_value = readings.at(1);\n *\n * C+: the fixed capacity keeps array<T, N> syntax; the optional\n * third policy argument is an additive C+ extension.\n *   array<int, 3, stack> readings = {10, 20, 30};\n *\n * Expected stdout (exact):\n *   COUNT 3 MIDDLE 20\n *   FIRST 10 LAST 30\n */\n#include \"stdlib/ctl/array.hp\"\n\nint main(void) {\n    array<int, 3, stack> readings = {10, 20, 30};\n    size_t item_count = readings.length();\n    int middle_value = readings.at(1);\n    int first_value = readings.front();\n    int last_value = readings.back();\n    println(\"COUNT\", item_count, \"MIDDLE\", middle_value);\n    println(\"FIRST\", first_value, \"LAST\", last_value);\n    return 0;\n}",
    "source": "examples/cplus_stl/array.cp"
  },
  {
    "id": "vector",
    "name": "Vector (dynamic)",
    "code": "/* C+ STL: vector\n *\n *   vector<int> readings;              // default memory\n *   vector<int, arena> readings;       // explicit memory\n *   readings.push(10);\n *   int middle = readings.at(1);\n *\n * Expected stdout (exact):\n *   COUNT 3 MIDDLE 20\n *   FRONT 10 BACK 30\n */\n#include \"stdlib/ctl/vector.hp\"\n\nint main(void) {\n    vector<int> readings;\n    readings.push(10);\n    readings.push(20);\n    readings.push(30);\n    size_t count = readings.length();\n    int middle = readings.at(1);\n    int front = readings.front();\n    int back = readings.back();\n    println(\"COUNT\", count, \"MIDDLE\", middle);\n    println(\"FRONT\", front, \"BACK\", back);\n    return 0;\n}"
  },
  {
    "id": "stack",
    "name": "Stack (LIFO)",
    "code": "/* C+ STL side by side: stack\n *\n * C++:\n *   stack<int> pending;\n *   pending.push(10);\n *   int top_value = pending.top();\n *   pending.pop();\n *\n * C+: the literal C+ template adds DataStack-backed CTL storage.\n *   stack<int, data_stack> pending;\n *   pending.push(10);\n *   int popped_value = pending.pop();\n *\n * Expected stdout (exact):\n *   SIZE 3 TOP 30\n *   POPPED 30 REMAIN 2\n */\n#include \"stdlib/ctl/stack.hp\"\n\nint main(void) {\n    stack<int, data_stack> pending;\n    pending.push(10);\n    pending.push(20);\n    pending.push(30);\n    int top_value = pending.top();\n    size_t item_count = pending.size();\n    int popped_value = pending.pop();\n    println(\"SIZE\", item_count, \"TOP\", top_value);\n    println(\"POPPED\", popped_value, \"REMAIN\", pending.size());\n    return 0;\n}",
    "source": "examples/cplus_stl/stack.cp"
  },
  {
    "id": "queue",
    "name": "Queue (FIFO)",
    "code": "/* C+ STL side by side: queue\n *\n * C++:\n *   queue<int> pending;\n *   pending.push(10);\n *   int front_value = pending.front();\n *   pending.pop();\n *\n * C+: the literal C+ template adds DataStack-backed CTL storage.\n *   queue<int, data_stack> pending;\n *   pending.push(10);\n *   int popped_value = pending.pop();\n *\n * Expected stdout (exact):\n *   SIZE 3 FRONT 10\n *   POPPED 10 REMAIN 2\n */\n#include \"stdlib/ctl/queue.hp\"\n\nint main(void) {\n    queue<int, data_stack> pending;\n    pending.push(10);\n    pending.push(20);\n    pending.push(30);\n    int front_value = pending.front();\n    size_t item_count = pending.size();\n    int popped_value = pending.pop();\n    println(\"SIZE\", item_count, \"FRONT\", front_value);\n    println(\"POPPED\", popped_value, \"REMAIN\", pending.size());\n    return 0;\n}",
    "source": "examples/cplus_stl/queue.cp"
  },
  {
    "id": "set",
    "name": "Set (unique values)",
    "code": "/* C+ STL side by side: set\n *\n * C++:\n *   set<int> values{10, 20};\n *   values.insert(10);\n *   bool has_ten = values.count(10) != 0;\n *   values.erase(20);\n *\n * C+: the literal C+ template adds scope-reclaimed DataStack nodes.\n *   set<int, scope> values;\n *   values.insert(10);\n *\n * Expected stdout (exact):\n *   SIZE 2 HAS10 1 HAS9 0\n *   AFTER_REMOVE 1 HAS20 false\n */\n#include \"stdlib/ctl/set.hp\"\n\nint main(void) {\n    set<int, scope> values;\n    values.insert(10);\n    values.insert(20);\n    values.insert(10);\n    int has_ten = values.contains(10);\n    int has_nine = values.contains(9);\n    size_t item_count = values.size();\n    values.erase(20);\n    println(\"SIZE\", item_count, \"HAS10\", has_ten, \"HAS9\", has_nine);\n    println(\"AFTER_REMOVE\", values.size(), \"HAS20\", values.contains(20));\n    return 0;\n}",
    "source": "examples/cplus_stl/set.cp"
  },
  {
    "id": "map",
    "name": "Map (key/value)",
    "code": "/* C+ STL side by side: map\n *\n * C++:\n *   map<int, int> scores;\n *   scores[1] = 100;\n *   int first_score = scores.at(1);\n *   scores.erase(1);\n *\n * C+: the literal C+ template preserves both key and value types and adds\n * scope-reclaimed DataStack nodes. find() is the nonfatal checked lookup.\n *   map<int, int, scope> scores;\n *   scores.insert({1, 100});\n *\n * Expected stdout (exact):\n *   SIZE 2 KEY1 100 HAS2 1\n *   AFTER_REMOVE 1 GET1_RC -1\n */\n#include \"stdlib/ctl/map.hp\"\n\nint main(void) {\n    map<int, int, scope> scores;\n    scores.insert({1, 100});\n    scores.insert({2, 200});\n    int first_score = scores.at(1);\n    int has_two = scores.contains(2);\n    size_t item_count = scores.size();\n    scores.erase(1);\n    int missing_value = -1;\n    scores.find(1, &missing_value);\n    println(\"SIZE\", item_count, \"KEY1\", first_score, \"HAS2\", has_two);\n    println(\"AFTER_REMOVE\", scores.size(), \"GET1_RC\", missing_value);\n    return 0;\n}",
    "source": "examples/cplus_stl/map.cp"
  },
  {
    "id": "deque",
    "name": "Deque (double-ended)",
    "code": "/* C+ STL side by side: deque\n *\n * C++:\n *   deque<int> items;\n *   items.push(20);\n *   items.push_front(10);\n *   int popped_value = items.front();\n *   items.pop_front();\n *\n * C+: the literal C+ template adds arena-backed DataStack storage.\n *   deque<int, arena> items;\n *   items.push(20);\n *   int popped_value = items.pop_front();\n *\n * Expected stdout (exact):\n *   SIZE 3 FRONT 10 BACK 30\n *   POPPED 10 REMAIN 2\n */\n#include \"stdlib/ctl/deque.hp\"\n\nint main(void) {\n    deque<int, arena> items;\n    items.push(20);\n    items.push_front(10);\n    items.push(30);\n    int front_value = items.front();\n    int back_value = items.back();\n    size_t item_count = items.size();\n    int popped_value = items.pop_front();\n    println(\"SIZE\", item_count, \"FRONT\", front_value, \"BACK\", back_value);\n    println(\"POPPED\", popped_value, \"REMAIN\", items.size());\n    return 0;\n}",
    "source": "examples/cplus_stl/deque.cp"
  },
  {
    "id": "list",
    "name": "List (doubly-linked)",
    "code": "/* C+ STL side by side: list\n *\n * C++:\n *   list<int> items{20, 30};\n *   items.push_front(10);\n *   int popped_value = items.back();\n *   items.pop();\n *\n * C+: the literal C+ template adds scope-reclaimed DataStack nodes.\n *   list<int, scope> items;\n *   items.push(20);\n *   int popped_value = items.pop();\n *\n * Expected stdout (exact):\n *   SIZE 3 MIDDLE 20\n *   POPPED 30 REMAIN 2\n */\n#include \"stdlib/ctl/list.hp\"\n\nint main(void) {\n    list<int, scope> items;\n    items.push(20);\n    items.push(30);\n    items.push_front(10);\n    int middle_value = items.at(1);\n    size_t item_count = items.size();\n    int popped_value = items.pop();\n    println(\"SIZE\", item_count, \"MIDDLE\", middle_value);\n    println(\"POPPED\", popped_value, \"REMAIN\", items.size());\n    return 0;\n}",
    "source": "examples/cplus_stl/list.cp"
  },
  {
    "id": "forward-list",
    "name": "Forward list",
    "code": "/* C+ STL side by side: forward list\n *\n * C++:\n *   std::forward_list<int> items;\n *   items.push_front(30);\n *   items.push_front(10);\n *   int front_value = items.front();\n *   items.pop_front();\n *\n * C+: unified list with trailing `forward` variant and DataStack memory.\n *   list<int, data_stack, type::forward> items;\n *   items.push_front(30);\n *   int popped_value = items.pop_front();\n *\n * Expected stdout (exact):\n *   SIZE 3 FRONT 10\n *   POPPED 10 REMAIN 2\n */\n#include \"stdlib/ctl/list.hp\"\n\nint main(void) {\n    list<int, data_stack, type::forward> items;\n    items.push_front(30);\n    items.push_front(20);\n    items.push_front(10);\n    int front_value = items.front();\n    size_t item_count = items.size();\n    int popped_value = items.pop_front();\n    println(\"SIZE\", item_count, \"FRONT\", front_value);\n    println(\"POPPED\", popped_value, \"REMAIN\", items.size());\n    return 0;\n}",
    "source": "examples/cplus_stl/forward_list.cp"
  },
  {
    "id": "priority-queue",
    "name": "Priority queue",
    "code": "/* C+ STL side by side: priority queue\n *\n * C++:\n *   std::priority_queue<int> ranked;\n *   ranked.push(30);\n *   ranked.push(10);\n *   int top_value = ranked.top();\n *   ranked.pop();\n *\n * C+: unified queue with arena memory and `priority` variant.\n *   queue<int, arena, type::priority> ranked;\n *   ranked.push(30);\n *   int popped_value = ranked.pop();\n *\n * Expected stdout (exact):\n *   SIZE 3 TOP 30\n *   POPPED 30 REMAIN 2\n */\n#include \"stdlib/ctl/queue.hp\"\n\nint main(void) {\n    queue<int, arena, type::priority> ranked;\n    ranked.push(30);\n    ranked.push(10);\n    ranked.push(20);\n    int top_value = ranked.top();\n    size_t item_count = ranked.size();\n    int popped_value = ranked.pop();\n    println(\"SIZE\", item_count, \"TOP\", top_value);\n    println(\"POPPED\", popped_value, \"REMAIN\", ranked.size());\n    return 0;\n}",
    "source": "examples/cplus_stl/priority_queue.cp"
  },
  {
    "id": "unordered-map",
    "name": "Unordered map (hash)",
    "code": "/* C+ STL side by side: unordered map\n *\n * C++:\n *   std::unordered_map<const char *, int> word_counts;\n *   word_counts[\"alpha\"] = 1;\n *   int alpha_count = word_counts.at(\"alpha\");\n *   word_counts.erase(\"alpha\");\n *\n * C+: unified map with arena memory and `unordered` hash variant.\n *   map<const char *, int, arena, type::unordered> word_counts;\n *   word_counts.insert({\"alpha\", 1});\n *\n * Expected stdout (exact):\n *   SIZE 2 ALPHA 1 HASBETA 1\n *   AFTER_REMOVE 1 HASALPHA 0\n */\n#include \"stdlib/ctl/map.hp\"\n\nint main(void) {\n    map<const char *, int, arena, type::unordered> word_counts;\n    word_counts.insert({\"alpha\", 1});\n    word_counts.insert({\"beta\", 2});\n    int alpha_count = word_counts.at(\"alpha\");\n    int has_beta = word_counts.contains(\"beta\");\n    size_t item_count = word_counts.size();\n    word_counts.erase(\"alpha\");\n    println(\"SIZE\", item_count, \"ALPHA\", alpha_count, \"HASBETA\", has_beta);\n    println(\"AFTER_REMOVE\", word_counts.size(), \"HASALPHA\", word_counts.contains(\"alpha\"));\n    return 0;\n}",
    "source": "examples/cplus_stl/unordered_map.cp"
  },
  {
    "id": "unordered-set",
    "name": "Unordered set (hash)",
    "code": "/* C+ STL side by side: unordered set\n *\n * C++:\n *   std::unordered_set<int> unique_ids{7, 3};\n *   unique_ids.insert(7);\n *   bool has_seven = unique_ids.count(7) != 0;\n *   unique_ids.erase(3);\n *\n * C+: unified set with arena memory and `unordered` hash variant.\n *   set<int, arena, type::unordered> unique_ids;\n *   unique_ids.insert(7);\n *\n * Expected stdout (exact):\n *   SIZE 2 HAS7 1 HAS4 0\n *   AFTER_REMOVE 1 HAS3 false\n */\n#include \"stdlib/ctl/set.hp\"\n\nint main(void) {\n    set<int, arena, type::unordered> unique_ids;\n    unique_ids.insert(7);\n    unique_ids.insert(3);\n    unique_ids.insert(7);\n    int has_seven = unique_ids.contains(7);\n    int has_four = unique_ids.contains(4);\n    size_t item_count = unique_ids.size();\n    unique_ids.erase(3);\n    println(\"SIZE\", item_count, \"HAS7\", has_seven, \"HAS4\", has_four);\n    println(\"AFTER_REMOVE\", unique_ids.size(), \"HAS3\", unique_ids.contains(3));\n    return 0;\n}",
    "source": "examples/cplus_stl/unordered_set.cp"
  },
  {
    "id": "flat-map-set",
    "name": "Flat map / flat set",
    "code": "/* C+ STL side by side: flat map / flat set\n *\n * C++:\n *   std::flat_map<int, int> scores{{1, 100}, {2, 200}};\n *   std::flat_set<int> unique_ids{10, 20};\n *   int first_score = scores.at(1);\n *\n * C+: unified map/set with arena policy and `flat` variant.\n *   map<int, int, arena, type::flat> scores;\n *   set<int, arena, type::flat> unique_ids;\n *\n * Expected stdout (exact):\n *   MAP 2 KEY1 100\n *   SET 2 HAS10 1\n */\n#include \"stdlib/ctl/map.hp\"\n#include \"stdlib/ctl/set.hp\"\n\nint main(void) {\n    map<int, int, arena, type::flat> scores;\n    scores.insert({1, 100});\n    scores.insert({2, 200});\n    int first_score = scores.at(1);\n\n    set<int, arena, type::flat> unique_ids;\n    unique_ids.insert(10);\n    unique_ids.insert(20);\n    int has_ten = unique_ids.contains(10);\n\n    println(\"MAP\", scores.size(), \"KEY1\", first_score);\n    println(\"SET\", unique_ids.size(), \"HAS10\", has_ten);\n    return 0;\n}",
    "source": "examples/cplus_stl/flat_map_flat_set.cp"
  },
  {
    "id": "checked-access",
    "name": "Checked access (try/catch)",
    "code": "/* Checked access: a bad index raises a catchable error. */\n#include \"stdlib/ctl/array.hp\"\n\nint main(int argc, char **argv) {\n    (void)argv;\n    array<int, 3, stack> values = {10, 20, 30};\n\n    size_t index = (size_t)argc + 9u;\n    try {\n        println(\"{}\", values.at(index));\n    } catch (Exception err) {\n        println(\"Caught: {}\", err.message);\n    }\n    return 0;\n}"
  },
  {
    "id": "raii-drop",
    "name": "RAII drop()",
    "code": "/* Deterministic cleanup with class and drop(). */\n#include \"stdlib/ctl/array.hp\"\n\nclass Counter {\n    int value;\n\n    Counter(int start) { this->value = start; }\n    void add(int amount) { this->value += amount; }\n    int get(void) { return this->value; }\n    void drop(void) { println(\"Counter drop value={}\", this->value); }\n};\n\nint main(void) {\n    Counter counter = Counter(10);\n    counter.add(5);\n    println(\"counter={}\", counter.get());\n    return 0;\n}"
  },
  {
    "id": "generic-swap",
    "name": "Generic swap (_Generic)",
    "code": "#include <stdio.h>\n\nstatic void swap_int(int *a, int *b) { int t = *a; *a = *b; *b = t; }\nstatic void swap_double(double *a, double *b) { double t = *a; *a = *b; *b = t; }\n#define SWAP(a, b) _Generic((a), int: swap_int, double: swap_double)(&(a), &(b))\n\nint main(void) {\n    int i1 = 1, i2 = 2;\n    double d1 = 1.5, d2 = 2.5;\n    SWAP(i1, i2);\n    SWAP(d1, d2);\n    printf(\"i=%d,%d d=%.1f,%.1f\\n\", i1, i2, d1, d2);\n    return 0;\n}"
  },
  {
    "id": "memory-datastack",
    "name": "Memory API: datastack<T> (LIFO)",
    "code": "/* C+ memory API: datastack<T> — LIFO scratch stack, allocate / deallocate.\n *\n * Expected stdout (exact):\n *   datastack value=42 deallocate_rc=0\n */\n#include <stdio.h>\n#include \"stdlib/datastack.hp\"\n\nint main(void) {\n    datastack<int> memory;\n    int* ptr = memory.allocate();\n    if (ptr == (int*)0) { printf(\"datastack alloc failed\\n\"); return 1; }\n    *ptr = 42;\n    int value = *ptr;\n    int rc = memory.deallocate(ptr);\n    printf(\"datastack value=%d deallocate_rc=%d\\n\", value, rc);\n    return rc == 0 ? 0 : 1;\n}",
    "source": "website/playground/examples.js (inline memory API example)"
  },
  {
    "id": "memory-pool",
    "name": "Memory API: pool<T> (slot pool)",
    "code": "/* C+ memory API: pool<T> — fixed-size slot pool, allocate / deallocate with ownership checks.\n *\n * Expected stdout (exact):\n *   pool deallocate_rc=0\n */\n#include <stdio.h>\n#include \"stdlib/mempool.hp\"\n\nint main(void) {\n    pool<int> memory;\n    int* ptr = memory.allocate();\n    if (ptr == (int*)0) { printf(\"pool alloc failed\\n\"); return 1; }\n    *ptr = 77;\n    int rc = memory.deallocate(ptr);\n    printf(\"pool deallocate_rc=%d\\n\", rc);\n    return rc == 0 ? 0 : 1;\n}",
    "source": "website/playground/examples.js (inline memory API example)"
  },
  {
    "id": "memory-arena",
    "name": "Memory API: arena (bump region)",
    "code": "/* C+ memory API: arena — bump region, allocate / reset.\n *\n * Note: the browser WASM build currently fails this allocation (arena\n * reservation); native builds run it and print the output below.\n *\n * Expected stdout (exact):\n *   arena value=99 used_before=4 used_after=0\n */\n#include <stdio.h>\n#include \"stdlib/arena.hp\"\n\nint main(void) {\n    arena memory;\n    int* ptr = (int*)memory.allocate(sizeof(int));\n    if (ptr == (int*)0) { printf(\"arena alloc failed\\n\"); return 1; }\n    *ptr = 99;\n    int value = *ptr;\n    unsigned long used_before = (unsigned long)memory.used();\n    memory.reset();\n    unsigned long used_after = (unsigned long)memory.used();\n    printf(\"arena value=%d used_before=%lu used_after=%lu\\n\", value, used_before, used_after);\n    return 0;\n}",
    "source": "website/playground/examples.js (inline memory API example)"
  },
  {
    "id": "memory-apis-all-in-one",
    "name": "Memory API: all three allocators",
    "code": "/* All three C+ memory allocation APIs in one runnable program:\n *   datastack<T> — LIFO scratch stack, allocate / deallocate\n *   pool<T>      — fixed-size slot pool, allocate / deallocate\n *   arena        — bump region, allocate / reset\n *\n * Note: the browser WASM build currently fails the arena allocation;\n * native builds run it and print the output below.\n *\n * Expected stdout (exact):\n *   === datastack<int> ===\n *   allocated first=10 second=20\n *   out-of-order deallocate(first) rc=-1 (expected -1)\n *   LIFO deallocate(second) rc=0 deallocate(first) rc=0 (expected 0 0)\n *   === pool<int> ===\n *   allocated first=100 live=1\n *   foreign deallocate(stack local) rc=-1 (expected -1)\n *   pool deallocate(first) rc=0 live=0 (expected 0 0)\n *   === arena ===\n *   allocated first=200 used=4\n *   after reset used=0 (expected 0)\n *   allocate(0) rejected=1 (expected 1)\n *   ALL MEMORY APIS OK\n */\n#include <stdio.h>\n#include \"stdlib/datastack.hp\"\n#include \"stdlib/mempool.hp\"\n#include \"stdlib/arena.hp\"\n\nint main(void) {\n    printf(\"=== datastack<int> ===\\n\");\n    datastack<int> stack_mem;\n    int* ds_first = stack_mem.allocate();\n    int* ds_second = stack_mem.allocate();\n    if (ds_first == (int*)0 || ds_second == (int*)0) {\n        printf(\"datastack: allocation failed\\n\");\n        return 1;\n    }\n    *ds_first = 10;\n    *ds_second = 20;\n    printf(\"allocated first=%d second=%d\\n\", *ds_first, *ds_second);\n\n    int ds_bad = stack_mem.deallocate(ds_first);\n    printf(\"out-of-order deallocate(first) rc=%d (expected -1)\\n\", ds_bad);\n\n    int ds_second_rc = stack_mem.deallocate(ds_second);\n    int ds_first_rc = stack_mem.deallocate(ds_first);\n    printf(\"LIFO deallocate(second) rc=%d deallocate(first) rc=%d (expected 0 0)\\n\",\n           ds_second_rc, ds_first_rc);\n\n    printf(\"=== pool<int> ===\\n\");\n    pool<int> pool_mem;\n    int* p_first = pool_mem.allocate();\n    if (p_first == (int*)0) {\n        printf(\"pool: allocation failed\\n\");\n        return 1;\n    }\n    *p_first = 100;\n    printf(\"allocated first=%d live=%lu\\n\", *p_first,\n           (unsigned long)pool_mem.live());\n\n    int local_value = 7;\n    int p_foreign = pool_mem.deallocate(&local_value);\n    printf(\"foreign deallocate(stack local) rc=%d (expected -1)\\n\", p_foreign);\n\n    int p_ok = pool_mem.deallocate(p_first);\n    printf(\"pool deallocate(first) rc=%d live=%lu (expected 0 0)\\n\", p_ok,\n           (unsigned long)pool_mem.live());\n\n    printf(\"=== arena ===\\n\");\n    arena arena_mem;\n    int* a_first = (int*)arena_mem.allocate(sizeof(int));\n    if (a_first == (int*)0) {\n        printf(\"arena: allocation failed\\n\");\n        return 1;\n    }\n    *a_first = 200;\n    printf(\"allocated first=%d used=%lu\\n\", *a_first,\n           (unsigned long)arena_mem.used());\n\n    arena_mem.reset();\n    printf(\"after reset used=%lu (expected 0)\\n\",\n           (unsigned long)arena_mem.used());\n\n    void* a_rejected = arena_mem.allocate(0u);\n    printf(\"allocate(0) rejected=%d (expected 1)\\n\",\n           a_rejected == (void*)0 ? 1 : 0);\n\n    printf(\"ALL MEMORY APIS OK\\n\");\n    return 0;\n}",
    "source": "website/playground/examples.js (inline memory API example)"
  },
  {
    "id": "stdlib-001-print-scan",
    "name": "StdLibs 001: Print Scan",
    "code": "/* StdLibs 001: C+ I/O via stdlib/io.hp (print, println, scan, read_int, read_line).\n *\n * Build & run (from repo root):\n *   c+ --no-werror examples/stdlibs/example_001_print_scan.cp -o /tmp/ex1\n *   printf \"42\\n7\\nhello C+\\n\" | /tmp/ex1\n */\n#include \"stdlib/io.hp\"\n\nint main(void) {\n    int a = 0;\n    print(\"Enter an integer (scan): \");\n    scan(a);\n    println(\"scan read: {}\", a);\n\n    error err;\n    int b = 0;\n    if (read_int(&b, &err) == STDLIB_OK) {\n        println(\"read_int read: {}\", b);\n    }\n\n    char line[64] = {0};\n    read_line(line, sizeof(line), &err);\n    if (read_line(line, sizeof(line), &err) == STDLIB_OK) {\n        println(\"read_line read: {}\", line);\n    }\n    return 0;\n}\n",
    "stdin": "42\n7\nhello C+\n",
    "source": "examples/stdlibs/example_001_print_scan.cp"
  },
  {
    "id": "stdlib-002-arrays",
    "name": "StdLibs 002: Arrays",
    "code": "/* StdLibs 002: fixed-size array<T, N, [policy]> with bounds checking and format printing.\n *\n * Build & run (from repo root):\n *   c+ --no-werror examples/stdlibs/example_002_arrays.cp -o /tmp/ex2 && /tmp/ex2\n */\n#include \"stdlib/ctl/array.hp\"\n\nint main(void) {\n    array<int, 5, stack> readings = {10, 20, 30};\n\n    println(\"Length is {}\", readings.length());\n    println(\"First is {} and last is {}\", readings.front(), readings.back());\n    println(\"Array is {}\", readings);\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_002_arrays.cp"
  },
  {
    "id": "stdlib-003-vectors",
    "name": "StdLibs 003: Vectors",
    "code": "/* StdLibs 003: growable vector<T, [policy]> with zero-heap data_stack/arena storage.\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_003_vectors.cp -o /tmp/ex3 && /tmp/ex3\n */\n#include \"stdlib/ctl/vector.hp\"\n\nint main(void) {\n    vector<int, data_stack> nums;\n    nums.push(10);\n    nums.push(20);\n    nums.push(30);\n\n    int last = nums.pop();\n    println(\"Popped {}, remaining={}\", last, nums);\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_003_vectors.cp"
  },
  {
    "id": "stdlib-004-strings",
    "name": "StdLibs 004: Strings",
    "code": "/* StdLibs 004: arena-backed string<policy> with append, length, and format printing.\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_004_strings.cp -o /tmp/ex4 && /tmp/ex4\n */\n#include \"stdlib/ctl/string.hp\"\n\nint main(void) {\n    string<arena> greeting = \"Hello\";\n    greeting.append(\", C+!\");\n    size_t len = greeting.length();\n\n    println(\"Greeting: {} (length {})\", greeting, len);\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_004_strings.cp"
  },
  {
    "id": "stdlib-005-deque-list",
    "name": "StdLibs 005: Deque List",
    "code": "/* StdLibs 005: deque<T, policy> and doubly-linked list<T, policy>.\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_005_deque_list.cp -o /tmp/ex5 && /tmp/ex5\n */\n#include \"stdlib/ctl/deque.hp\"\n#include \"stdlib/ctl/list.hp\"\n\nint main(void) {\n    deque<int, arena> dq;\n    dq.push_back(20);\n    dq.push_front(10);\n    dq.push_back(30);\n    int df = dq.front();\n    int db = dq.back();\n    println(\"Deque: {} (front={}, back={})\", dq, df, db);\n\n    list<int, pool> lst;\n    lst.push_back(100);\n    lst.push_front(50);\n    println(\"List len={} front={} back={}\", lst.length(), lst.front(), lst.back());\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_005_deque_list.cp"
  },
  {
    "id": "stdlib-006-stack-queue",
    "name": "StdLibs 006: Stack Queue",
    "code": "/* StdLibs 006: stack<T, policy> (LIFO) and queue<T, policy> (FIFO).\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_006_stack_queue.cp -o /tmp/ex6 && /tmp/ex6\n */\n#include \"stdlib/ctl/stack.hp\"\n#include \"stdlib/ctl/queue.hp\"\n\nint main(void) {\n    stack<int, data_stack> st;\n    st.push(1);\n    st.push(2);\n    println(\"Stack top={} pop={}\", st.top(), st.pop());\n\n    queue<int, data_stack> q;\n    q.push(10);\n    q.push(20);\n    println(\"Queue front={} pop={}\", q.front(), q.pop());\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_006_stack_queue.cp"
  },
  {
    "id": "stdlib-007-maps-sets",
    "name": "StdLibs 007: Maps Sets",
    "code": "/* StdLibs 007: map<K, V, policy>, set<T, policy>, unordered_map, and unordered_set.\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_007_maps_sets.cp -o /tmp/ex7 && /tmp/ex7\n */\n#include \"stdlib/ctl/map.hp\"\n#include \"stdlib/ctl/set.hp\"\n\nint main(void) {\n    map<int, int, arena> scores;\n    scores.insert({1, 95});\n    scores.insert({2, 88});\n\n    set<int, arena> tags;\n    tags.insert(10);\n    tags.insert(20);\n\n    unordered_map<int, int, data_stack> fast_map;\n    fast_map.insert({7, 777});\n\n    println(\"User 1={}, has tag 10={}, fast[7]={}\",\n            scores.at(1), tags.contains(10), fast_map.at(7));\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_007_maps_sets.cp"
  },
  {
    "id": "stdlib-008-try-catch",
    "name": "StdLibs 008: Try Catch",
    "code": "/* StdLibs 008: try/catch exception handling on checked container bounds.\n *\n * Build & run (from repo root):\n *   c+ --no-werror examples/stdlibs/example_008_try_catch.cp -o /tmp/ex8 && /tmp/ex8\n */\n#include \"stdlib/ctl/array.hp\"\n\nint main(int argc, char **argv) {\n    (void)argv;\n    array<int, 5, arena> arr = {10, 20, 30};\n    size_t idx = (size_t)argc + 9u;\n\n    try {\n        int val = arr.at(idx);\n        println(\"Value: {}\", val);\n    } catch (Exception err) {\n        println(\"Caught exception (code {}): {}\", err.code, err.message);\n    }\n\n    println(\"Program continues, array is {}\", arr);\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_008_try_catch.cp"
  },
  {
    "id": "stdlib-009-raii-scope",
    "name": "StdLibs 009: Raii Scope",
    "code": "/* StdLibs 009: deterministic RAII cleanup at scope exit (no GC, no malloc/free).\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_009_raii_scope.cp -o /tmp/ex9 && /tmp/ex9\n */\n#include \"stdlib/ctl/vector.hp\"\n#include \"stdlib/ctl/string.hp\"\n\nint main(void) {\n    {\n        vector<int, data_stack> inner;\n        inner.push(1);\n        inner.push(2);\n        string<arena> label = \"scoped\";\n        size_t len = inner.length();\n        println(\"Inner {} len={}\", label, len);\n    }\n    println(\"Inner scope cleaned up deterministically\");\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_009_raii_scope.cp"
  },
  {
    "id": "stdlib-010-text-io-files",
    "name": "StdLibs 010: Text Io Files",
    "code": "/* StdLibs 010: text I/O, files, strings, trim, and conversion.\n *\n * Covers the everyday helpers that are easy to miss:\n *   - print / println (the `{}` placeholder form)\n *   - scan / read_int / read_line (stdlib/io.hp)\n *   - file open / read / write / drop (stdlib/file.hp)\n *   - string trim / remove / replace / split (stdlib/string.hp)\n *   - explicit strtol / strtod conversion (no hidden parser)\n *\n * Build & run (from repo root):\n *   c+ --no-werror examples/stdlibs/example_010_text_io_files.cp -o /tmp/ex10\n *   printf \"42\\n99\\n  Ada Lovelace  \\n\" | /tmp/ex10\n *\n * `--no-werror` is used because scan() carries a provenance warning today;\n * the program itself is checked and runs without a runtime violation.\n */\n#include <stdlib.h>\n#include <string.h>\n#include \"stdlib/io.hp\"\n#include \"stdlib/string.hp\"\n#include \"stdlib/file.hp\"\n\n/* Small, explicit file reader.  The RAII `file` wrapper owns the handle, so\n * every return path closes it without a manual fclose(). */\nstatic int read_file(const char *path, char *buf, size_t cap, size_t *out_len,\n                     error *err) {\n    file input = file(path, \"rb\");\n    size_t n;\n    if (buf == NULL || cap == 0 || out_len == NULL) {\n        error_fail_cat(err, STDLIB_CATEGORY_INVALID, CPLUS_EXIT_IO,\n                       \"read_file: invalid buffer\");\n        return STDLIB_FAIL;\n    }\n    if (!input.is_open()) {\n        error_fail_cat(err, STDLIB_CATEGORY_IO, CPLUS_EXIT_IO,\n                       \"read_file: cannot open file\");\n        return STDLIB_FAIL;\n    }\n    n = fread(buf, 1, cap - 1, input.native());\n    buf[n] = '\\0';\n    *out_len = n;\n    input.drop();\n    return STDLIB_OK;\n}\n\nint main(void) {\n    error err = error();\n\n    /* 1. print / println -------------------------------------------------- */\n    print(\"C+ text I/O demo\\n\");\n    println(\"println formats values: int={} double={} text={}\", 7, 3.5, \"ok\");\n\n    /* 2. scan / read_int / read_line ------------------------------------- */\n    int scanned = 0;\n    print(\"Enter an integer (scan): \");\n    scan(scanned);\n    println(\"scan={}\", scanned);\n\n    int parsed = 0;\n    if (read_int(&parsed, &err) == STDLIB_OK) {\n        println(\"read_int={}\", parsed);\n    } else {\n        println(\"read_int failed: {}\", err.what());\n    }\n\n    char line[64] = {0};\n    if (read_line(line, sizeof(line), &err) == STDLIB_OK) {\n        println(\"read_line='{}'\", line);\n    } else {\n        println(\"read_line failed: {}\", err.what());\n    }\n\n    /* 3. string trim / remove / replace ----------------------------------- */\n    string spaced = string(\"  alpha, beta, gamma  \");\n    spaced.trim();\n    println(\"trim='{}' len={}\", spaced.c_str(), spaced.len());\n\n    string text = string(\"alpha, beta, gamma\");\n    text.replace(\",\", \" \");\n    println(\"replace='{}'\", text.c_str());\n\n    text.remove(\" beta\");\n    println(\"remove='{}'\", text.c_str());\n\n    /* 4. string split on a delimiter -------------------------------------- */\n    string csv = string(\"red,green,blue\");\n    char fields[3][16] = {{0}};\n    size_t field_count = csv.split(',', &fields[0][0], 3, 16);\n    println(\"split={} first='{}' second='{}' third='{}'\", field_count,\n            fields[0], fields[1], fields[2]);\n\n    /* 5. explicit conversion (strtol / strtod) ---------------------------- */\n    char endbuf[2] = {0};\n    char *end = endbuf;\n    long number = strtol(\"1234\", &end, 10);\n    double real = strtod(\"2.75\", &end);\n    println(\"convert int={} double={}\", number, real);\n\n    /* 6. file write then read back ---------------------------------------- */\n    const char *path = \"cplus_example_010.txt\";\n    file output = file(path, \"wb\");\n    if (output.is_open()) {\n        output.write(\"line one\\nline two\\n\");\n        output.drop();\n    }\n\n    char file_text[128] = {0};\n    size_t file_len = 0;\n    if (read_file(path, file_text, sizeof(file_text), &file_len, &err) ==\n        STDLIB_OK) {\n        println(\"file bytes={} contents='{}'\", file_len, file_text);\n    } else {\n        println(\"file read failed: {}\", err.what());\n    }\n\n    /* 7. RAII cleanup: strings and file handles close at scope exit. */\n    spaced.drop();\n    text.drop();\n    csv.drop();\n    println(\"done\");\n    return 0;\n}\n",
    "stdin": "42\n7\nhello C+\n",
    "source": "examples/stdlibs/example_010_text_io_files.cp"
  },
  {
    "id": "stdlib-011-language-tour",
    "name": "StdLibs 011: Language Tour",
    "code": "/* StdLibs 011: a compact tour of C+ language syntax.\n *\n * Shows the syntax that is not container-specific:\n *   - class with constructor, this->, methods, and a drop() destructor\n *   - struct and enum declarations\n *   - switch, for, while, and a helper function\n *   - try / catch around a checked container access\n *\n * Build & run (from repo root):\n *   c+ examples/stdlibs/example_011_language_tour.cp -o /tmp/ex11\n *   /tmp/ex11\n */\n#include \"stdlib/ctl/array.hp\"\n\nclass Counter {\n    int value;\n\n    Counter(int start) { this->value = start; }\n\n    void add(int amount) { this->value += amount; }\n\n    int get(void) { return this->value; }\n\n    void drop(void) { println(\"Counter drop value={}\", this->value); }\n};\n\nstruct Point {\n    int x;\n    int y;\n};\n\nenum Color { COLOR_RED, COLOR_GREEN, COLOR_BLUE };\n\nstatic int twice(int value) { return value * 2; }\n\nint main(int argc, char **argv) {\n    (void)argv;\n\n    /* class + constructor + methods + RAII drop */\n    Counter counter = Counter(10);\n    counter.add(5);\n    println(\"counter={} twice={}\", counter.get(), twice(counter.get()));\n\n    /* struct + field access */\n    struct Point point = {3, 4};\n    println(\"point=({},{})\", point.x, point.y);\n\n    /* enum + switch */\n    enum Color color = COLOR_GREEN;\n    switch (color) {\n    case COLOR_RED:\n        println(\"color=red\");\n        break;\n    case COLOR_GREEN:\n        println(\"color=green\");\n        break;\n    case COLOR_BLUE:\n        println(\"color=blue\");\n        break;\n    default:\n        println(\"color=unknown\");\n        break;\n    }\n\n    /* for + while loops */\n    int sum = 0;\n    for (int i = 0; i < 4; i++) {\n        sum += i;\n    }\n    int n = 3;\n    while (n > 0) {\n        sum += n;\n        n--;\n    }\n    println(\"sum={}\", sum);\n\n    /* checked access + try/catch */\n    array<int, 3, stack> values = {1, 2, 3};\n    size_t idx = (size_t)argc + 5u;\n    try {\n        println(\"values[{}]={}\", idx, values.at(idx));\n    } catch (Exception err) {\n        println(\"caught code={} message={}\", err.code, err.message);\n    }\n\n    println(\"done\");\n    return 0;\n}\n",
    "source": "examples/stdlibs/example_011_language_tour.cp"
  },
  {
    "id": "safelib-001-alloc-s",
    "name": "SafeLibs 001: Alloc S",
    "code": "/* SafeLibs 001: tracked heap allocation with malloc_s / calloc_s / realloc_s / free_s.\n *\n * Build & run (from repo root):\n *   c+ examples/safelibs/example_001_alloc_s.cp -o /tmp/ex_s1 && /tmp/ex_s1\n */\n#include \"stdlib/safe/safe_alloc.h\"\n#include \"stdlib/io.hp\"\n\nint main(void) {\n    int *nums = (int *)calloc_s(4, sizeof(int));\n    if (nums == NULL) {\n        println(\"calloc_s failed\");\n        return 1;\n    }\n\n    nums[0] = 10;\n    nums[1] = 20;\n    nums[2] = 30;\n    nums[3] = 40;\n    println(\"Allocated {} ints ({} bytes)\", ptr_count_s(nums), ptr_size_s(nums));\n\n    int *grown = (int *)realloc_s(nums, 6 * sizeof(int));\n    if (grown == NULL) {\n        free_s(nums);\n        return 1;\n    }\n    grown[4] = 50;\n    grown[5] = 60;\n    println(\"Grown to {} bytes, last={}\", ptr_size_s(grown), grown[5]);\n\n    free_s(grown);\n    return 0;\n}\n",
    "source": "examples/safelibs/example_001_alloc_s.cp"
  },
  {
    "id": "safelib-002-memory-s",
    "name": "SafeLibs 002: Memory S",
    "code": "/* SafeLibs 002: bounds-checked memory operations (memcpy_s / memset_s / memmove_s).\n *\n * Build & run (from repo root):\n *   c+ examples/safelibs/example_002_memory_s.cp -o /tmp/ex_s2 && /tmp/ex_s2\n */\n#include \"stdlib/safe/safe_memory.h\"\n#include \"stdlib/io.hp\"\n\nint main(void) {\n    unsigned char src[4] = {1, 2, 3, 4};\n    unsigned char dst[8] = {0};\n\n    if (memcpy_s(dst, sizeof(dst), src, sizeof(src)) != 0) return 1;\n    if (memset_s(dst + 4, 4, 0x2A, 4) != 0) return 1;\n    if (memmove_s(dst + 2, sizeof(dst) - 2, dst, 4) != 0) return 1;\n\n    println(\"dst[0]={} dst[2]={} dst[5]={}\", (int)dst[0], (int)dst[2], (int)dst[5]);\n    return 0;\n}\n",
    "source": "examples/safelibs/example_002_memory_s.cp"
  },
  {
    "id": "safelib-003-string-s",
    "name": "SafeLibs 003: String S",
    "code": "/* SafeLibs 003: bounds-checked C strings (strcpy_s / strcat_s / strnlen_s).\n *\n * Build & run (from repo root):\n *   c+ examples/safelibs/example_003_string_s.cp -o /tmp/ex_s3 && /tmp/ex_s3\n */\n#include \"stdlib/safe/safe_string.h\"\n#include \"stdlib/io.hp\"\n\nint main(void) {\n    char buf[32] = {0};\n\n    if (strcpy_s(buf, sizeof(buf), \"Hello\") != 0) return 1;\n    if (strcat_s(buf, sizeof(buf), \", SafeLibs!\") != 0) return 1;\n\n    size_t len = strnlen_s(buf, sizeof(buf));\n    println(\"buf='{}' len={}\", buf, len);\n    return 0;\n}\n",
    "source": "examples/safelibs/example_003_string_s.cp"
  },
  {
    "id": "safelib-004-format-s",
    "name": "SafeLibs 004: Format S",
    "code": "/* SafeLibs 004: checked formatting (snprintf_s / sprintf_s / printf_s).\n *\n * Build & run (from repo root):\n *   c+ examples/safelibs/example_004_format_s.cp -o /tmp/ex_s4 && /tmp/ex_s4\n */\n#include \"stdlib/safe/safe_format.h\"\n#include \"stdlib/io.hp\"\n\nint main(void) {\n    char out[48] = {0};\n    int written = snprintf_s(out, sizeof(out), \"item=%s count=%d\", \"widget\", 7);\n    if (written < 0) return 1;\n\n    char copy[48] = {0};\n    if (sprintf_s(copy, sizeof(copy), \"%s\", out) < 0) return 1;\n\n    printf_s(\"Formatted (%d bytes): %s\\n\", written, copy);\n    return 0;\n}\n",
    "source": "examples/safelibs/example_004_format_s.cp"
  },
  {
    "id": "safelib-006-safe-c-dropin",
    "name": "SafeLibs 006: Safe C Dropin",
    "code": "/* SafeLibs 006: drop-in hardened standard C calls via stdlib/safe/safe_c.h.\n *\n * Build & run (from repo root):\n *   c+ examples/safelibs/example_006_safe_c_dropin.cp -o /tmp/ex_s6 && /tmp/ex_s6\n */\n#include \"stdlib/safe/safe_c.h\"\n#include \"stdlib/io.hp\"\n\nint main(void) {\n    char *buf = (char *)malloc(32);\n    if (buf == NULL) return 1;\n\n    memset(buf, 0, 32);\n    strcpy(buf, \"Drop-in safe C\");\n    println(\"buf='{}' tracked_bytes={}\", buf, ptr_size_s(buf));\n\n    free(buf);\n    return 0;\n}\n",
    "source": "examples/safelibs/example_006_safe_c_dropin.cp"
  },
    {
    "id": "viz-factorial",
    "name": "Visualizer: Factorial (recursion)",
    "code": "/* Visualizer example: recursion and return values.\n * Press Visualize to step through the calls and watch the stack grow and shrink.\n *\n * Expected stdout (exact):\n *   4! = 24\n */\n#include <stdio.h>\n\nint factorial(int n) {\n    if (n <= 1) {\n        return 1;\n    }\n    return n * factorial(n - 1);\n}\n\nint main(void) {\n    int n = 4;\n    int result = factorial(n);\n    printf(\"%d! = %d\\n\", n, result);\n    return 0;\n}",
    "source": "website/playground/examples.js (inline visualizer example)"
  },
    {
    "id": "viz-array-sum",
    "name": "Visualizer: Array sum (loops)",
    "code": "/* Visualizer example: arrays, loops and if inside a for loop.\n *\n * Expected stdout (exact):\n *   sum = 15\n *   max = 5\n */\n#include <stdio.h>\n\nint main(void) {\n    int values[5] = {1, 2, 3, 4, 5};\n    int sum = 0;\n    int max = values[0];\n    for (int i = 0; i < 5; i++) {\n        sum += values[i];\n        if (values[i] > max) {\n            max = values[i];\n        }\n    }\n    printf(\"sum = %d\\n\", sum);\n    printf(\"max = %d\\n\", max);\n    return 0;\n}",
    "source": "website/playground/examples.js (inline visualizer example)"
  },
    {
    "id": "viz-fizzbuzz",
    "name": "Visualizer: FizzBuzz (if/else)",
    "code": "/* Visualizer example: if/else branches and modulo.\n *\n * Expected stdout (exact):\n *   1\n *   2\n *   Fizz\n *   4\n *   Buzz\n *   Fizz\n *   7\n *   8\n *   Fizz\n *   Buzz\n */\n#include <stdio.h>\n\nint main(void) {\n    for (int i = 1; i <= 10; i++) {\n        if (i % 15 == 0) {\n            printf(\"FizzBuzz\\n\");\n        } else if (i % 3 == 0) {\n            printf(\"Fizz\\n\");\n        } else if (i % 5 == 0) {\n            printf(\"Buzz\\n\");\n        } else {\n            printf(\"%d\\n\", i);\n        }\n    }\n    return 0;\n}",
    "source": "website/playground/examples.js (inline visualizer example)"
  }

];
