/* C+ STL side by side: unordered map
 *
 * C++:
 *   std::unordered_map<const char *, int> word_counts;
 *   word_counts["alpha"] = 1;
 *   int alpha_count = word_counts.at("alpha");
 *   word_counts.erase("alpha");
 *
 * C+: unified map with arena memory and `unordered` hash variant.
 *   map<const char *, int, arena, type::unordered> word_counts;
 *   word_counts.insert({"alpha", 1});
 *
 * Expected stdout (exact):
 *   SIZE 2 ALPHA 1 HASBETA 1
 *   AFTER_REMOVE 1 HASALPHA 0
 */
#include "stdlib/ctl/map.hp"

int main(void) {
    map<const char *, int, arena, type::unordered> word_counts;
    word_counts.insert({"alpha", 1});
    word_counts.insert({"beta", 2});
    int alpha_count = word_counts.at("alpha");
    int has_beta = word_counts.contains("beta");
    size_t item_count = word_counts.size();
    word_counts.erase("alpha");
    println("SIZE", item_count, "ALPHA", alpha_count, "HASBETA", has_beta);
    println("AFTER_REMOVE", word_counts.size(), "HASALPHA", word_counts.contains("alpha"));
    return 0;
}
