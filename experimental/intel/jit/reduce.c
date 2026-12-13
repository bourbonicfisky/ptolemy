// Ordinary x86-64 macOS argument order: RDI, RSI, RDX.
typedef unsigned long long Word;

Word reduce(const Word *data, Word count, Word x) {
#ifdef ZERO_SEED
    x = 0;
#endif
    do {
        Word value = data[count - 1];
        x = REDUCE;
    } while (--count);
    return x;
}
