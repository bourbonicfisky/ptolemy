// Core 2 fixture with two callers of mix and a nested return through wrap.
typedef unsigned long long Word;

__attribute__((noinline)) static Word mix(Word x) {
    return __builtin_bswap64(x + 17);
}

__attribute__((noinline)) static Word wrap(Word x) {
    return mix(x) + 3;
}

Word caller(Word x) {
    return mix(wrap(x)) + 7;
}
