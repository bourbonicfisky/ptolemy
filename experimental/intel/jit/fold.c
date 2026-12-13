// Freestanding x86-64 leaf. The fifth argument is a guest pointer.
typedef unsigned long long Word;

Word fold(Word unused1, Word unused2, Word x, Word count, const Word *data) {
    do {
#ifdef FOLD_XOR
        x ^= data[count - 1];
#else
        x += data[count - 1];
#endif
    } while (--count);
    return x;
}
