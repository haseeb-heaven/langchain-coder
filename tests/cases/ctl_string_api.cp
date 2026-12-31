/* std::string-parity API for the managed string<policy> type: append/assign,
 * insert/resize/reserve/shrink_to_fit, find_from/rfind, owned substr, data,
 * front/back, and the dynamic read_line reader (no fixed scratch cap).
 * stdin: a 700-byte line, then "short line\r\n", then EOF. */
#include "stdlib/ctl/string.hp"

int main(void) {
    string<arena> s = "Hello";
    string<arena> part;
    string<arena> line;
    int ok;
    int rl;

    ok = s.append(" World") == 0;
    println("append={} len={} text={}", ok, s.size(), s);
    ok = s.assign("abc") == 0;
    println("assign={} text={}", ok, s);
    ok = s.insert(1, "XY") == 0;
    println("insert={} text={}", ok, s);
    println("insert_oob={}", s.insert(99, "z") == -1);
    ok = s.resize(2, 'z') == 0;
    println("resize={} text={} len={}", ok, s, s.size());
    ok = s.reserve(64) == 0;
    println("reserve={} cap_ok={}", ok, s.capacity() >= 64u);
    println("shrink={}", s.shrink_to_fit() == 0);
    println("front={} back={} data_ok={}", s.front(), s.back(),
            s.data() != (char*)0);
    s.assign("abracadabra");
    println("find={} find_from={} rfind={}", s.find("bra"),
            s.find_from("bra", 2), s.rfind("bra"));
    println("find_from_oob={}", s.find_from("bra", 12) == -1);
    part = s.substr(2, 3);
    println("substr={} len={}", part, part.size());
    part = s.substr(11, 5);
    println("substr_oob=[{}] len={}", part, part.size());

    rl = line.read_line();
    println("rl1={} len={} first={} last={}", rl, line.size(), line.first(),
            line.back());
    rl = line.read_line();
    println("rl2={} text={}", rl, line);
    rl = line.read_line();
    println("rl3_eof={} keeps={}", rl == STDLIB_EOF, line.size());
    return 0;
}
