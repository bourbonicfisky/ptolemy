// Two local targets let the guest change a callback without changing code.
typedef unsigned long long Word;
typedef Word (*Callback)(Word);

#ifdef TABLE
Word caller(Word x, Callback *slot, Word index) {
    return slot[index](x) + 7;
}
#elif defined(POINTER_SLOT)
Word caller(Word x, Callback *slot) {
    return (*slot)(x) + 7;
}
#else
Word caller(Word x, Callback fn) {
#ifdef TAIL_CALL
    return fn(x);
#elif defined(SPILL)
    volatile Callback saved = fn;
    return saved(x) + 7;
#else
    return fn(x) + 7;
#endif
}
#endif

Word first(Word x) {
    return __builtin_bswap64(x + 17);
}

Word second(Word x) {
    return x + 5;
}
