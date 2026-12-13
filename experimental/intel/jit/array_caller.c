typedef unsigned long long Word;

__attribute__((noinline)) static Word sum(const Word *data, Word count, Word x) {
    do {
        x += data[count - 1];
    } while (--count);
    return x;
}

Word caller(const Word *data, Word count, Word x) {
    return __builtin_bswap64(sum(data, count, x)) + 7;
}
