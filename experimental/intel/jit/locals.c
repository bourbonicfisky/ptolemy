// Force real stack slots to survive a non-inlined call.
typedef unsigned long long Word;

__attribute__((noinline)) static Word mix(Word x) {
    return __builtin_bswap64(x + 17);
}

Word caller(Word x) {
    volatile Word a = x;
    volatile Word b = x + 5;
    volatile Word c = mix(x);
    return (a ^ b) + c;
}
