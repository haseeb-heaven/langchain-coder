/* stdlib/uuid.hp: RFC 9562 UUID parse, format, compare and generation. */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/string.hp"
#include "stdlib/uuid.hp"

int main(void) {
    error err = error();
    uuid value = uuid();
    uuid other = uuid();
    uuid parsed = uuid();
    char text[UUID_TEXT_SIZE];
    char small[8];
    unsigned char bytes[UUID_BYTE_SIZE];
    unsigned char small_bytes[8];
    unsigned char raw[4];
    string owned = string("");
    int status;

    /* A default uuid is the nil UUID. */
    printf("nil %d %d %d\n", value.is_nil(), value.version(), value.variant());
    status = value.to_text(text, sizeof(text), &err);
    printf("nil-text %d %s\n", status, text);

    /* Parse canonical lowercase, uppercase and braced forms. */
    status = parsed.parse("123e4567-e89b-12d3-a456-426614174000", &err);
    printf("parse %d %d %d %d\n", status, parsed.version(), parsed.variant(),
           parsed.is_nil());
    printf("parse-time %lld\n", parsed.timestamp_ms());
    owned = parsed.text();
    printf("parse-text %s\n", owned.c_str());
    status = other.parse("123E4567-E89B-12D3-A456-426614174000", &err);
    printf("upper %d %d\n", status, parsed.equals(&other));
    status = other.parse("{123e4567-e89b-12d3-a456-426614174000}", &err);
    printf("braced %d %d\n", status, parsed.equals(&other));
    status = other.to_text(text, sizeof(text), &err);
    printf("text %d %s\n", status, text);

    /* Malformed text is rejected and leaves the destination unchanged. */
    status = other.parse("123e4567-e89b-12d3-a456-42661417400", &err);
    printf("short %d %d %s\n", status, err.failed_now(), err.what());
    status = other.parse("123e4567-e89b-12d3-a456-42661417400g", &err);
    printf("badhex %d %d\n", status, err.failed_now());
    status = other.parse("123e4567-e89b-12d3-a456426614174000", &err);
    printf("dash %d %d\n", status, err.failed_now());
    status = other.parse(NULL, &err);
    printf("null-text %d %d\n", status, err.failed_now());
    printf("unchanged %d\n", parsed.equals(&other));

    /* Formatting bounds and byte access. */
    status = parsed.to_text(small, sizeof(small), &err);
    printf("small %d %d '%s'\n", status, err.failed_now(), small);
    status = parsed.to_text(NULL, UUID_TEXT_SIZE, &err);
    printf("null-out %d\n", status);
    status = parsed.to_bytes(bytes, sizeof(bytes), &err);
    printf("bytes %d %02x%02x%02x%02x\n", status, bytes[0], bytes[1], bytes[2], bytes[3]);
    status = parsed.to_bytes(small_bytes, sizeof(small_bytes), &err);
    printf("bytes-small %d\n", status);
    status = other.from_bytes(bytes, sizeof(bytes), &err);
    printf("from-bytes %d %d\n", status, parsed.equals(&other));
    status = other.from_bytes(bytes, 4, &err);
    printf("from-bytes-short %d\n", status);

    /* Copy and helpers. */
    value.copy_from(&parsed);
    printf("copy %d %d\n", value.equals(&parsed), value.is_nil());
    printf("hex %d %d %d\n", uuid_hex_value('a'), uuid_hex_value('F'), uuid_hex_value('g'));
    printf("os-random %d\n", uuid_os_random_bytes(raw, sizeof(raw)));

    /* Version 4 generation. */
    status = value.generate_random(&err);
    printf("v4 %d %d %d %d\n", status, value.version(), value.variant(), value.is_nil());
    status = other.generate_random(&err);
    printf("v4-distinct %d\n", value.equals(&other));
    status = parsed.generate_random(&err);
    printf("v4-second %d %d\n", status, parsed.version());

    /* Version 7 generation carries the creation timestamp. */
    status = value.generate_time(&err);
    printf("v7 %d %d %d %d\n", status, value.version(), value.variant(),
           value.timestamp_ms() > 1500000000000LL);
    status = other.generate_time(&err);
    printf("v7-second %d %d\n", status, other.version());
    printf("distinct %d\n", value.equals(&other) ? 0 : 1);
    owned.drop();
    return 0;
}
