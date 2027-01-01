/* Managed string<policy>::resize must fail deterministically when the managed
 * region refuses the growth (issue #1028).  A request past the 64 MiB
 * managed-string reserve used to spin forever inside the CTL vector resize
 * loop instead of returning -1; the string must stay intact. */
#include "stdlib/ctl/string.hp"

int main(void) {
    string<arena> s = "abc";
    int rc;

    rc = s.resize(70000000, 'x');
    println("resize_refused rc={} size={} text=[{}]", rc, s.size(), s);

    rc = s.resize(5, 'z');
    println("resize_grow rc={} size={} text=[{}]", rc, s.size(), s);

    rc = s.resize(2, 'z');
    println("resize_shrink rc={} size={} text=[{}]", rc, s.size(), s);
    return 0;
}
