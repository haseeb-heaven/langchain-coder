/* Managed string<policy>: a `const char *` argument that points into the
 * string's own buffer must not corrupt it (issue #1027).  assign() used to
 * clear, and insert()/append()/replace() used to shift, the very buffer the
 * argument was read from.  Every self-referencing call is checked for both the
 * return code and the resulting bytes. */
#include "stdlib/ctl/string.hp"

int main(void) {
    string<arena> s = "abc";
    int rc;

    rc = s.assign(s.c_str());
    println("assign_self rc={} size={} text=[{}]", rc, s.size(), s);

    rc = s.assign(s.c_str() + 1);
    println("assign_offset rc={} size={} text=[{}]", rc, s.size(), s);

    rc = s.assign(s.c_str() + s.size());
    println("assign_terminator rc={} size={} text=[{}]", rc, s.size(), s);

    s.assign("abc");
    rc = s.insert(0, s.c_str());
    println("insert_front rc={} size={} text=[{}]", rc, s.size(), s);

    s.assign("abcdefgh");
    rc = s.insert(5, s.c_str() + 3);
    println("insert_straddle rc={} size={} text=[{}]", rc, s.size(), s);

    s.assign("abcdefgh");
    rc = s.insert(1, s.c_str() + 3);
    println("insert_tail rc={} size={} text=[{}]", rc, s.size(), s);

    s.assign("abc");
    rc = s.append(s.c_str());
    println("append_self rc={} size={} text=[{}]", rc, s.size(), s);

    s.assign("abcxyz");
    rc = s.replace("abc", s.c_str() + 3);
    println("replace_self rc={} size={} text=[{}]", rc, s.size(), s);
    return 0;
}
