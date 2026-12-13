// Compile as a freestanding x86-64 Mach-O leaf. The first two arguments
// are unused so all live arguments fit in the current guest register set.
typedef unsigned long long Word;

Word mix(Word unused1, Word unused2, Word x, Word count, Word step) {
    do {
        x ^= count;
        x += step;
    } while (--count);
    return x;
}
