typedef unsigned long long Word;

__attribute__((noinline)) static Word combine(const volatile Word *p) {
    return __builtin_bswap64(*p);
}

Word caller(Word x) {
    volatile Word a = x + 5;
    return combine(&a) + 7;
}
